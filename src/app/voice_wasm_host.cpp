#include "app/voice_wasm_host.h"

#include "app/voice_answer_check.h"

#include "wasm_export.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstring>

extern "C" int forevertas_wamr_fuel_left(wasm_exec_env_t exec_env);

namespace forevertas::app {

namespace voice_wasm {
QString hostVersion() { return QStringLiteral("wamr-2.4.6-fast+fuel1/host2"); }
namespace {
std::atomic<int> fuelScale{1};
}
void setFuelScaleForChecks(int scale) { fuelScale = scale < 1 ? 1 : scale; }
std::int64_t fuelBudget(std::int64_t base) { return base * fuelScale.load(); }
namespace {
thread_local const std::atomic<bool> *checkStop = nullptr;
}
void setCheckStop(const std::atomic<bool> *stop) { checkStop = stop; }
bool checkStopRequested() { return checkStop && checkStop->load(); }
}  // namespace voice_wasm

namespace {

using voice_wasm::kInterface;

bool runtimeReady()
{
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] {
        RuntimeInitArgs args;
        std::memset(&args, 0, sizeof args);
        args.mem_alloc_type = Alloc_With_System_Allocator;
        ok = wasm_runtime_full_init(&args);
    });
    if (ok) {
        thread_local bool threadReady = false;
        if (!threadReady) threadReady = wasm_runtime_init_thread_env();
        return threadReady;
    }
    return false;
}

// LEB128 u32 reader over the module bytes.
bool readU32(const QByteArray &b, qsizetype &pos, quint32 &value)
{
    value = 0;
    for (int shift = 0; shift < 35; shift += 7) {
        if (pos >= b.size()) return false;
        const auto byte = static_cast<quint8>(b[pos++]);
        value |= quint32(byte & 0x7f) << shift;
        if (!(byte & 0x80)) return true;
    }
    return false;
}

// The checks WAMR's API does not offer: no start section, the memory's declared maximum.
QString checkSections(const QByteArray &wasm)
{
    if (wasm.size() < 8 || !wasm.startsWith(QByteArray("\0asm\1\0\0\0", 8))) return QStringLiteral("not a WebAssembly 1.0 module");
    qsizetype pos = 8;
    bool memorySeen = false;
    while (pos < wasm.size()) {
        const auto id = static_cast<quint8>(wasm[pos++]);
        quint32 size = 0;
        if (!readU32(wasm, pos, size) || size > wasm.size() - pos) return QStringLiteral("truncated section");
        const qsizetype end = pos + size;
        if (id == 2) return QStringLiteral("the module imports something (voice modules import nothing)");
        if (id == 8) return QStringLiteral("the module has a start function (use _initialize)");
        if (id == 5) {
            qsizetype p = pos;
            quint32 count = 0, flags = 0, initial = 0, maximum = 0;
            if (!readU32(wasm, p, count) || count != 1) return QStringLiteral("the module must define exactly one memory");
            if (!readU32(wasm, p, flags) || !readU32(wasm, p, initial)) return QStringLiteral("bad memory section");
            if (flags != 1) return QStringLiteral("the memory must declare a maximum (and not be shared or 64-bit)");
            if (!readU32(wasm, p, maximum)) return QStringLiteral("bad memory section");
            if (maximum > voice_wasm::kMaxPages || initial > maximum)
                return QStringLiteral("memory maximum %1 pages (limit %2)").arg(maximum).arg(voice_wasm::kMaxPages);
            memorySeen = true;
        }
        pos = end;
    }
    if (!memorySeen) return QStringLiteral("the module defines no memory");
    return {};
}

struct ExportSpec {
    const char *name;
    std::vector<wasm_valkind_t> params, results;
};

const std::vector<ExportSpec> &requiredExports()
{
    static const std::vector<ExportSpec> specs = {
        {"fv_interface", {}, {WASM_I32}},
        {"fv_alloc", {WASM_I32}, {WASM_I32}},
        {"fv_free", {WASM_I32, WASM_I32}, {}},
        {"fv_init", {WASM_I32, WASM_I32}, {WASM_I64}},
        {"fv_understand", {WASM_I32, WASM_I32}, {WASM_I64}},
        {"fv_selftest", {}, {WASM_I64}},
        {"fv_info", {}, {WASM_I64}},
    };
    return specs;
}

bool validUtf8(const QByteArray &bytes) { return QString::fromUtf8(bytes).toUtf8() == bytes; }

QByteArray compact(const QJsonObject &object) { return QJsonDocument(object).toJson(QJsonDocument::Compact); }

}  // namespace

struct VoiceWasmInstance::Impl {
    QByteArray bytes;  // WAMR keeps pointers into the loaded binary
    wasm_module_t module = nullptr;
    wasm_module_inst_t instance = nullptr;
    wasm_exec_env_t env = nullptr;
    wasm_function_inst_t fInterface = nullptr, fAlloc = nullptr, fFree = nullptr, fInit = nullptr,
                         fUnderstand = nullptr, fSelftest = nullptr, fInfo = nullptr, fInitialize = nullptr;
    std::int64_t budget = 0;  // fuel left for the current host call

    ~Impl()
    {
        if (env) wasm_runtime_destroy_exec_env(env);
        if (instance) wasm_runtime_deinstantiate(instance);
        if (module) wasm_runtime_unload(module);
    }

    // One wasm call inside the current budget. argv holds params in, results out (i64 = 2 cells).
    VoiceWasmCall::Status call(wasm_function_inst_t f, std::uint32_t argc, std::uint32_t *argv, QString *error)
    {
        if (budget <= 0) { *error = QStringLiteral("fuel exhausted"); return VoiceWasmCall::Status::Fuel; }
        const int limit = static_cast<int>(std::min<std::int64_t>(budget, INT_MAX));
        wasm_runtime_set_instruction_count_limit(env, limit);
        const bool ok = wasm_runtime_call_wasm(env, f, argc, argv);
        const int left = forevertas_wamr_fuel_left(env);
        budget -= limit - std::max(left, 0);
        if (ok) return VoiceWasmCall::Status::Ok;
        const char *exception = wasm_runtime_get_exception(instance);
        *error = QString::fromUtf8(exception ? exception : "trap");
        wasm_runtime_clear_exception(instance);
        return error->contains(QLatin1String("instruction limit exceeded")) ? VoiceWasmCall::Status::Fuel
                                                                          : VoiceWasmCall::Status::Trap;
    }

    // Copies a result handle out of the module and releases it.
    VoiceWasmCall::Status take(std::uint64_t handle, qsizetype maxOut, QByteArray *out, QString *error)
    {
        const auto ptr = static_cast<std::uint32_t>(handle >> 32), len = static_cast<std::uint32_t>(handle);
        if (!ptr || !len) { *error = QStringLiteral("empty result"); return VoiceWasmCall::Status::BadResult; }
        if (len > maxOut) { *error = QStringLiteral("result of %1 bytes (limit %2)").arg(len).arg(maxOut); return VoiceWasmCall::Status::BadResult; }
        if (!wasm_runtime_validate_app_addr(instance, ptr, len)) {
            wasm_runtime_clear_exception(instance);
            *error = QStringLiteral("result outside the module memory");
            return VoiceWasmCall::Status::BadResult;
        }
        *out = QByteArray(static_cast<const char *>(wasm_runtime_addr_app_to_native(instance, ptr)), len);
        std::uint32_t argv[2] = {ptr, len};
        return call(fFree, 2, argv, error);
    }

    // fn(ptr, len) -> handle, with the input copied into a buffer from fv_alloc.
    VoiceWasmCall run(wasm_function_inst_t f, const QByteArray *input, qsizetype maxIn, qsizetype maxOut, std::int64_t fuel)
    {
        VoiceWasmCall result;
        budget = fuel;
        std::uint32_t argv[2] = {0, 0};
        std::uint32_t argc = 0;
        std::uint32_t inPtr = 0;
        if (input) {
            if (input->size() > maxIn) {
                result.status = VoiceWasmCall::Status::BadResult;
                result.error = QStringLiteral("input of %1 bytes (limit %2)").arg(input->size()).arg(maxIn);
                return result;
            }
            argv[0] = static_cast<std::uint32_t>(input->size());
            result.status = call(fAlloc, 1, argv, &result.error);
            if (result.ok()) {
                inPtr = argv[0];
                if (!inPtr || !wasm_runtime_validate_app_addr(instance, inPtr, std::max<qsizetype>(input->size(), 1))) {
                    wasm_runtime_clear_exception(instance);
                    result.status = VoiceWasmCall::Status::BadResult;
                    result.error = QStringLiteral("fv_alloc gave no usable buffer");
                } else {
                    if (!input->isEmpty())
                        std::memcpy(wasm_runtime_addr_app_to_native(instance, inPtr), input->constData(), input->size());
                    argv[0] = inPtr;
                    argv[1] = static_cast<std::uint32_t>(input->size());
                    argc = 2;
                }
            }
        }
        if (result.ok() || !input) {
            result.status = call(f, argc, argv, &result.error);
            if (result.ok()) {
                const std::uint64_t handle = std::uint64_t(argv[0]) | (std::uint64_t(argv[1]) << 32);
                result.status = take(handle, maxOut, &result.out, &result.error);
            }
            if (result.ok() && input) {
                std::uint32_t freeArgv[2] = {inPtr, static_cast<std::uint32_t>(input->size())};
                result.status = call(fFree, 2, freeArgv, &result.error);
            }
        }
        result.fuel = fuel - budget;
        if (!result.ok()) result.out.clear();
        return result;
    }
};

VoiceWasmInstance::VoiceWasmInstance(std::unique_ptr<Impl> impl) : d(std::move(impl)) {}
VoiceWasmInstance::~VoiceWasmInstance() = default;

std::unique_ptr<VoiceWasmInstance> VoiceWasmInstance::create(const QByteArray &wasm, QString *error)
{
    if (!runtimeReady()) { *error = QStringLiteral("the WebAssembly runtime did not start"); return {}; }
    if (wasm.size() > voice_wasm::kMaxModuleBytes) { *error = QStringLiteral("module larger than 16 MiB"); return {}; }
    if (QString why = checkSections(wasm); !why.isEmpty()) { *error = why; return {}; }
    auto d = std::make_unique<Impl>();
    d->bytes = QByteArray(wasm.constData(), wasm.size());
    char buffer[256] = {};
    d->module = wasm_runtime_load(reinterpret_cast<std::uint8_t *>(d->bytes.data()), static_cast<std::uint32_t>(d->bytes.size()),
                                  buffer, sizeof buffer);
    if (!d->module) { *error = QStringLiteral("invalid module: %1").arg(QString::fromUtf8(buffer)); return {}; }
    if (wasm_runtime_get_import_count(d->module) != 0) { *error = QStringLiteral("the module imports something"); return {}; }
    bool memoryExported = false;
    for (int i = 0, n = wasm_runtime_get_export_count(d->module); i < n; ++i) {
        wasm_export_t e;
        wasm_runtime_get_export_type(d->module, i, &e);
        if (e.kind == WASM_IMPORT_EXPORT_KIND_MEMORY && std::strcmp(e.name, "memory") == 0) memoryExported = true;
    }
    if (!memoryExported) { *error = QStringLiteral("the module does not export its memory as \"memory\""); return {}; }
    d->instance = wasm_runtime_instantiate(d->module, 256 * 1024, 0, buffer, sizeof buffer);
    if (!d->instance) { *error = QStringLiteral("instantiation failed: %1").arg(QString::fromUtf8(buffer)); return {}; }
    wasm_memory_inst_t memory = wasm_runtime_get_default_memory(d->instance);
    if (!memory || wasm_memory_get_max_page_count(memory) > voice_wasm::kMaxPages) {
        *error = QStringLiteral("memory maximum above %1 pages").arg(voice_wasm::kMaxPages);
        return {};
    }
    d->env = wasm_runtime_create_exec_env(d->instance, 256 * 1024);
    if (!d->env) { *error = QStringLiteral("no execution environment"); return {}; }
    auto lookup = [&](const ExportSpec &spec, wasm_function_inst_t *out) {
        wasm_function_inst_t f = wasm_runtime_lookup_function(d->instance, spec.name);
        if (!f) { *error = QStringLiteral("missing export %1").arg(QLatin1String(spec.name)); return false; }
        const std::uint32_t np = wasm_func_get_param_count(f, d->instance), nr = wasm_func_get_result_count(f, d->instance);
        std::vector<wasm_valkind_t> params(np), results(nr);
        if (np) wasm_func_get_param_types(f, d->instance, params.data());
        if (nr) wasm_func_get_result_types(f, d->instance, results.data());
        if (params != spec.params || results != spec.results) {
            *error = QStringLiteral("export %1 has the wrong signature").arg(QLatin1String(spec.name));
            return false;
        }
        *out = f;
        return true;
    };
    const auto &specs = requiredExports();
    wasm_function_inst_t *targets[] = {&d->fInterface, &d->fAlloc, &d->fFree, &d->fInit, &d->fUnderstand, &d->fSelftest, &d->fInfo};
    for (size_t i = 0; i < specs.size(); ++i)
        if (!lookup(specs[i], targets[i])) return {};
    if (wasm_runtime_lookup_function(d->instance, "_initialize")
        && !lookup(ExportSpec{"_initialize", {}, {}}, &d->fInitialize))
        return {};
    return std::unique_ptr<VoiceWasmInstance>(new VoiceWasmInstance(std::move(d)));
}

VoiceWasmCall VoiceWasmInstance::init(const QByteArray &capabilities)
{
    std::int64_t fuel = voice_wasm::fuelBudget(voice_wasm::kFuelInit), used = 0;
    if (d->fInitialize) {
        VoiceWasmCall result;
        d->budget = fuel;
        result.status = d->call(d->fInitialize, 0, nullptr, &result.error);
        used = fuel - d->budget;
        result.fuel = used;
        if (!result.ok()) return result;
        fuel -= used;
    }
    VoiceWasmCall result = d->run(d->fInit, &capabilities, voice_wasm::kMaxCapabilities, voice_wasm::kMaxInitOut, fuel);
    result.fuel += used;
    return result;
}

VoiceWasmCall VoiceWasmInstance::interfaceVersion(int *version)
{
    VoiceWasmCall result;
    const std::int64_t budget = voice_wasm::fuelBudget(voice_wasm::kFuelInfo);
    d->budget = budget;
    std::uint32_t argv[2] = {0, 0};
    result.status = d->call(d->fInterface, 0, argv, &result.error);
    result.fuel = budget - d->budget;
    *version = result.ok() ? static_cast<int>(argv[0]) : 0;
    return result;
}

VoiceWasmCall VoiceWasmInstance::info()
{
    return d->run(d->fInfo, nullptr, 0, voice_wasm::kMaxInfoOut, voice_wasm::fuelBudget(voice_wasm::kFuelInfo));
}

VoiceWasmCall VoiceWasmInstance::selftest()
{
    return d->run(d->fSelftest, nullptr, 0, voice_wasm::kMaxSelftestOut, voice_wasm::fuelBudget(voice_wasm::kFuelSelftest));
}

VoiceWasmCall VoiceWasmInstance::understand(const QByteArray &request)
{
    return d->run(d->fUnderstand, &request, voice_wasm::kMaxRequest, voice_wasm::kMaxUnderstandOut,
                  voice_wasm::fuelBudget(voice_wasm::kFuelUnderstand));
}

namespace {

QString checkSteps(const QJsonValue &value, int minSteps, bool *tooMany = nullptr)
{
    if (!value.isArray()) return QStringLiteral("steps is not a list");
    const QJsonArray steps = value.toArray();
    const QString count = QStringLiteral("%1 steps (allowed %2..%3)").arg(steps.size()).arg(minSteps).arg(voice_wasm::kMaxSteps);
    if (steps.size() < minSteps) return count;
    for (const QJsonValue &step : steps) {
        const QJsonObject s = step.toObject();
        if (!step.isObject() || !s.value(QLatin1String("capability")).isString()
            || s.value(QLatin1String("capability")).toString().isEmpty() || !s.value(QLatin1String("args")).isObject())
            return QStringLiteral("a step is not {capability, args}");
    }
    if (steps.size() > voice_wasm::kMaxSteps) {
        if (tooMany) *tooMany = true;
        return count;
    }
    return {};
}

QJsonObject parseObject(const QByteArray &bytes, QString *error)
{
    if (!validUtf8(bytes)) { *error = QStringLiteral("not UTF-8"); return {}; }
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
        *error = QStringLiteral("not a JSON object (%1)").arg(parse.errorString());
        return {};
    }
    return doc.object();
}

// The capabilities a response would run (program steps and every clarify option's steps).
QSet<QString> usedCapabilities(const QJsonObject &response)
{
    QSet<QString> names;
    auto add = [&](const QJsonArray &steps) {
        for (const QJsonValue &s : steps) names.insert(s.toObject().value(QLatin1String("capability")).toString());
    };
    add(response.value(QLatin1String("steps")).toArray());
    for (const QJsonValue &o : response.value(QLatin1String("options")).toArray())
        add(o.toObject().value(QLatin1String("steps")).toArray());
    return names;
}

// Self-test comparison: every field of `expect` except the ones the spec leaves free.
QString compareExpect(const QJsonObject &response, const QJsonObject &expect)
{
    static const QSet<QString> ignored = {QStringLiteral("say"), QStringLiteral("repaired"), QStringLiteral("debug"),
                                          QStringLiteral("id"), QStringLiteral("module"), QStringLiteral("interface"),
                                          QStringLiteral("context_revision")};
    if (!expect.contains(QLatin1String("kind"))) return QStringLiteral("case without expected kind");
    for (auto it = expect.begin(); it != expect.end(); ++it) {
        if (ignored.contains(it.key())) continue;
        if (response.value(it.key()) != it.value())
            return QStringLiteral("%1: got %2, expected %3")
                .arg(it.key(),
                     QString::fromUtf8(QJsonDocument(QJsonArray{response.value(it.key())}).toJson(QJsonDocument::Compact)),
                     QString::fromUtf8(QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact)));
    }
    return {};
}

}  // namespace

QString checkVoiceResponseShape(const QJsonObject &response, const QJsonObject &request, bool *tooManySteps)
{
    if (response.value(QLatin1String("interface")).toInt(-1) != kInterface) return QStringLiteral("interface is not 1");
    if (response.value(QLatin1String("id")) != request.value(QLatin1String("id"))) return QStringLiteral("id does not echo the request");
    if (request.contains(QLatin1String("context_revision"))
        && response.value(QLatin1String("context_revision")) != request.value(QLatin1String("context_revision")))
        return QStringLiteral("context_revision does not echo the request");
    const QString kind = response.value(QLatin1String("kind")).toString();
    if (kind == QLatin1String("program")) return checkSteps(response.value(QLatin1String("steps")), 1, tooManySteps);
    if (kind == QLatin1String("clarify")) {
        if (!response.value(QLatin1String("question_id")).isString() || !response.value(QLatin1String("question")).isString())
            return QStringLiteral("clarify without question_id/question");
        const QJsonValue options = response.value(QLatin1String("options"));
        if (!options.isArray() || options.toArray().size() > voice_wasm::kMaxOptions)
            return QStringLiteral("clarify options are not a list of at most %1").arg(voice_wasm::kMaxOptions);
        for (const QJsonValue &o : options.toArray()) {
            if (!o.isObject() || !o.toObject().value(QLatin1String("label")).isString())
                return QStringLiteral("a clarify option has no label");
            if (QString why = checkSteps(o.toObject().value(QLatin1String("steps")), 1); !why.isEmpty())
                return QStringLiteral("clarify option: %1").arg(why);
        }
        return {};
    }
    if (kind == QLatin1String("refuse"))
        return response.value(QLatin1String("reason")).isString() ? QString() : QStringLiteral("refuse without reason");
    if (kind == QLatin1String("none")) return {};
    if (kind == QLatin1String("bind")) {
        // The module needs the app to bind these intents to the current run, then asks again.
        const QJsonValue intents = response.value(QLatin1String("intents"));
        if (!intents.isArray() || intents.toArray().isEmpty() || intents.toArray().size() > voice_wasm::kMaxSteps)
            return QStringLiteral("bind without 1..%1 intents").arg(voice_wasm::kMaxSteps);
        for (const QJsonValue &i : intents.toArray())
            if (!i.isObject()) return QStringLiteral("a bind intent is not an object");
        return {};
    }
    return QStringLiteral("unknown kind \"%1\"").arg(kind);
}

VoiceModuleInfo parseVoiceModuleInfo(const QJsonObject &infoObject)
{
    VoiceModuleInfo mi;
    mi.raw = infoObject;
    mi.name = infoObject.value(QLatin1String("name")).toString();
    mi.version = infoObject.value(QLatin1String("version")).toString();
    mi.builtFrom = infoObject.value(QLatin1String("built_from")).toString();
    mi.changelog = infoObject.value(QLatin1String("changelog")).toString();
    mi.interfaceVersion = infoObject.value(QLatin1String("interface")).toInt();
    mi.selftestCases = infoObject.value(QLatin1String("selftest")).toObject().value(QLatin1String("cases")).toInt();
    for (const QJsonValue &v : infoObject.value(QLatin1String("requires")).toArray()) mi.required << v.toString();
    for (const QJsonValue &v : infoObject.value(QLatin1String("optional")).toArray()) mi.optional << v.toString();
    return mi;
}

std::unique_ptr<VoiceModule> VoiceModule::load(const QByteArray &wasm, const QByteArray &capabilities,
                                               const VoiceResponseValidator &validator, LoadResult *result,
                                               bool runSelftest)
{
    LoadResult local;
    LoadResult &r = result ? *result : local;
    r = LoadResult{};
    r.sha256 = sha256Hex(wasm);
    QElapsedTimer clock;
    clock.start();
    auto fail = [&](const QString &why) -> std::unique_ptr<VoiceModule> {
        r.ok = false;
        r.reason = why;
        r.selftest.elapsedMs = clock.elapsed();
        return {};
    };
    QString error;
    QJsonObject caps = parseObject(capabilities, &error);
    if (!error.isEmpty()) return fail(QStringLiteral("capabilities document: %1").arg(error));
    QSet<QString> available;
    for (const QJsonValue &c : caps.value(QLatin1String("capabilities")).toArray())
        available.insert(c.toObject().value(QLatin1String("name")).toString());

    auto module = std::unique_ptr<VoiceModule>(new VoiceModule);
    module->wasm_ = wasm;
    module->capabilities_ = capabilities;
    // The app's answer check (src/app/voice_answer_check.h), from the same capabilities
    // document: every self-test answer and every later answer passes it, whoever loads the module.
    module->rules_ = VoiceAnswerRules(caps);
    module->sha256_ = r.sha256;
    module->instance_ = VoiceWasmInstance::create(wasm, &error);
    VoiceWasmInstance *instance = module->instance_.get();
    if (!instance) return fail(error);

    int version = 0;
    if (VoiceWasmCall c = instance->interfaceVersion(&version); !c.ok()) return fail(QStringLiteral("fv_interface: %1").arg(c.error));
    if (version != kInterface) return fail(QStringLiteral("interface %1 (this ForeverTAS speaks %2)").arg(version).arg(kInterface));

    VoiceWasmCall info = instance->info();
    if (!info.ok()) return fail(QStringLiteral("fv_info: %1").arg(info.error));
    const QJsonObject infoObject = parseObject(info.out, &error);
    if (!error.isEmpty()) return fail(QStringLiteral("fv_info: %1").arg(error));
    VoiceModuleInfo &mi = module->info_;
    mi = parseVoiceModuleInfo(infoObject);
    r.info = mi;
    if (mi.version.isEmpty()) return fail(QStringLiteral("fv_info has no version"));
    if (mi.interfaceVersion != kInterface) return fail(QStringLiteral("fv_info says interface %1").arg(mi.interfaceVersion));
    QStringList missing;
    for (const QString &name : mi.required)
        if (!available.contains(name)) missing << name;
    if (!missing.isEmpty()) return fail(QStringLiteral("needs capabilities this ForeverTAS lacks: %1").arg(missing.join(QLatin1String(", "))));

    VoiceWasmCall init = instance->init(capabilities);
    r.selftest.initFuel = init.fuel;
    if (!init.ok()) return fail(QStringLiteral("fv_init: %1").arg(init.error));
    const QJsonObject initObject = parseObject(init.out, &error);
    if (!error.isEmpty()) return fail(QStringLiteral("fv_init: %1").arg(error));
    if (initObject.value(QLatin1String("ok")) != QJsonValue(true))
        return fail(QStringLiteral("fv_init refused: %1").arg(initObject.value(QLatin1String("error")).toString()));

    if (!runSelftest) {
        r.selftest.elapsedMs = clock.elapsed();
        r.ok = true;
        return module;
    }
    VoiceWasmCall list = instance->selftest();
    if (!list.ok()) return fail(QStringLiteral("fv_selftest: %1").arg(list.error));
    const QJsonObject listObject = parseObject(list.out, &error);
    if (!error.isEmpty()) return fail(QStringLiteral("fv_selftest: %1").arg(error));
    const QJsonArray cases = listObject.value(QLatin1String("cases")).toArray();
    VoiceSelftestSummary &st = r.selftest;
    st.cases = cases.size();
    if (cases.isEmpty()) return fail(QStringLiteral("the module has no self-test cases"));
    QByteArray firstRequest, firstAnswer;
    for (int i = 0; i < cases.size(); ++i) {
        if (voice_wasm::checkStopRequested()) return fail(QStringLiteral("stopped: ForeverTAS is closing"));
        const QJsonObject c = cases[i].toObject();
        const QJsonObject request = c.value(QLatin1String("request")).toObject();
        const QJsonObject expect = c.value(QLatin1String("expect")).toObject();
        const bool must = c.value(QLatin1String("must")).toBool();
        const QString label = QStringLiteral("self-test case %1 (%2)").arg(i + 1).arg(request.value(QLatin1String("id")).toString());
        bool runnable = true;
        for (const QString &name : usedCapabilities(expect))
            if (!available.contains(name)) runnable = false;
        if (!runnable) {
            if (must) return fail(QStringLiteral("%1 must run but uses a capability this ForeverTAS lacks").arg(label));
            ++st.skipped;
            continue;
        }
        const QByteArray requestBytes = compact(request);
        VoiceAnswer answer = module->understand(requestBytes);
        ++st.ran;
        st.maxFuel = std::max(st.maxFuel, answer.fuel);
        if (!answer.ok()) return fail(QStringLiteral("%1: %2").arg(label, answer.error));
        if (QString why = compareExpect(answer.response, expect); !why.isEmpty()) return fail(QStringLiteral("%1: %2").arg(label, why));
        if (const VoiceAnswerCheck check = CheckVoiceAnswer(answer.response, request,
                                                            request.value(QLatin1String("context_revision")).toInteger(),
                                                            module->rules_);
            !check.ok)
            return fail(QStringLiteral("%1: rejected by the app validator: %2").arg(label, check.problem));
        if (validator) {
            if (QString why = validator(answer.response, request); !why.isEmpty())
                return fail(QStringLiteral("%1: rejected by the app: %2").arg(label, why));
        }
        if (firstRequest.isEmpty()) { firstRequest = requestBytes; firstAnswer = compact(answer.response); }
        ++st.passed;
    }
    if (st.ran * 10 < st.cases * 9)
        return fail(QStringLiteral("only %1 of %2 self-test cases can run here (90% needed)").arg(st.ran).arg(st.cases));
    // A request must not depend on the ones before it: the first case again, after all others.
    if (!firstRequest.isEmpty()) {
        VoiceAnswer again = module->understand(firstRequest);
        if (!again.ok() || compact(again.response) != firstAnswer)
            return fail(QStringLiteral("the first self-test case answers differently after the others (state between requests)"));
    }
    if (module->faults_ != 0) return fail(QStringLiteral("fault during the self-test"));
    st.elapsedMs = clock.elapsed();
    r.ok = true;
    return module;
}

bool VoiceModule::rebuild(QString *error)
{
    instance_ = VoiceWasmInstance::create(wasm_, error);
    if (!instance_) return false;
    VoiceWasmCall init = instance_->init(capabilities_);
    if (!init.ok()) { *error = init.error; instance_.reset(); return false; }
    QJsonObject o = parseObject(init.out, error);
    if (!error->isEmpty() || o.value(QLatin1String("ok")) != QJsonValue(true)) {
        if (error->isEmpty()) *error = QStringLiteral("fv_init refused");
        instance_.reset();
        return false;
    }
    return true;
}

VoiceAnswer VoiceModule::understand(const QByteArray &request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    VoiceAnswer answer;
    answer.module = info_.version;
    QElapsedTimer clock;
    clock.start();
    QString error;
    const QJsonObject requestObject = parseObject(request, &error);
    if (!error.isEmpty()) {
        answer.status = VoiceWasmCall::Status::BadResult;
        answer.error = QStringLiteral("request: %1").arg(error);
        return answer;
    }
    if (request.size() > voice_wasm::kMaxRequest) {
        // The host's limit: the module never saw it, so it is no fault of the module.
        answer.status = VoiceWasmCall::Status::BadResult;
        answer.error = QStringLiteral("input of %1 bytes (limit %2)").arg(request.size()).arg(voice_wasm::kMaxRequest);
        return answer;
    }
    if (!instance_ && !rebuild(&error)) {
        answer.status = VoiceWasmCall::Status::Trap;
        answer.error = QStringLiteral("rebuild: %1").arg(error);
        ++faults_;
        return answer;
    }
    VoiceWasmCall call = instance_->understand(request);
    answer.status = call.status;
    answer.error = call.error;
    answer.fuel = call.fuel;
    if (call.ok()) {
        answer.response = parseObject(call.out, &error);
        bool tooManySteps = false;
        if (error.isEmpty()) error = checkVoiceResponseShape(answer.response, requestObject, &tooManySteps);
        if (!error.isEmpty()) {
            answer.status = tooManySteps ? VoiceWasmCall::Status::TooManySteps : VoiceWasmCall::Status::BadResult;
            answer.error = error;
            answer.response = {};
        }
    }
    if (!answer.ok()) {
        // Too much for one request says something about the request, not the module.
        if (!answer.tooMuch()) ++faults_;
        instance_.reset();  // no half-updated module state survives a stopped request
    }
    answer.elapsedUs = clock.nsecsElapsed() / 1000;
    return answer;
}

void VoiceModuleChain::setEntries(std::vector<Entry> entries)
{
    std::lock_guard<std::mutex> lock(mutex_);
    entries_ = std::move(entries);
}

std::vector<VoiceModuleChain::Entry> VoiceModuleChain::entries() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_;
}

VoiceAnswer VoiceModuleChain::understand(const QByteArray &request, const VoiceResponseValidator &validator)
{
    const std::vector<Entry> chain = entries();
    const QJsonObject requestObject = QJsonDocument::fromJson(request).object();
    VoiceAnswer last;
    last.status = VoiceWasmCall::Status::Trap;
    last.error = QStringLiteral("no voice module");
    QStringList faults;
    for (const Entry &entry : chain) {
        if (!entry.module || entry.module->faults() >= voice_wasm::kFaultsBeforeSkip) continue;
        VoiceAnswer answer = entry.module->understand(request);
        answer.module = entry.label;
        if (answer.ok()) {
            const VoiceAnswerCheck check = CheckVoiceAnswer(
                    answer.response, requestObject, requestObject.value(QLatin1String("context_revision")).toInteger(),
                    entry.module->rules());
            if (!check.ok) {
                answer.status = VoiceWasmCall::Status::BadResult;
                answer.error = QStringLiteral("rejected by the app validator: %1").arg(check.problem);
                answer.response = {};
            }
        }
        if (answer.ok() && validator) {
            if (QString why = validator(answer.response, requestObject); !why.isEmpty()) {
                answer.status = VoiceWasmCall::Status::BadResult;
                answer.error = QStringLiteral("rejected by the app: %1").arg(why);
                answer.response = {};
            }
        }
        if (answer.ok()) {
            if (!faults.isEmpty()) answer.error = faults.join(QLatin1String("; "));  // what the preferred modules did
            return answer;
        }
        faults << QStringLiteral("%1: %2").arg(entry.label, answer.error);
        if (!last.tooMuch()) last = answer;  // that is what the user can act on
    }
    last.error = faults.isEmpty() ? last.error : faults.join(QLatin1String("; "));
    return last;
}

QByteArray sha256Hex(const QByteArray &bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(); }

}  // namespace forevertas::app
