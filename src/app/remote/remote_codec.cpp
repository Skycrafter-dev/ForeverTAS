#include "searches/window_clock_evidence.h"
#include "app/remote/remote_codec.h"
#include "searches/release_search_features.h"

#include "evaluators/scripted_target_evaluator.h"
#include "searches/algorithm_registry.h"

#include "mutations/input_insertion_mutator.h"

#include <QJsonDocument>
#include <QJsonValue>
#include <cmath>

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace forevertas::app::remote {
namespace {

using forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction;
using forevervalidator::experimental::PhysicsSandboxCudaConditionOpcode;
using forevervalidator::experimental::PhysicsSandboxCudaConditionValue;
using forevervalidator::experimental::PhysicsSandboxCudaConditionWindow;
using forevervalidator::experimental::PhysicsSandboxInputAction;
using forevervalidator::experimental::PhysicsSandboxInputValueKind;
using forevervalidator::experimental::PhysicsSandboxSwitchState;

// 64-bit counts travel as text (a JSON number keeps 53 bits)
QJsonValue U64(std::uint64_t value) {
    return QString::number(value);
}
std::uint64_t ToU64(const QJsonValue &value) {
    bool ok = false;
    const std::uint64_t parsed = value.toString().toULongLong(&ok);
    if (!ok) throw std::runtime_error("remote: a count is not a number");
    return parsed;
}
QJsonValue Duration(std::chrono::steady_clock::duration value) {
    return U64(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(value).count()));
}
std::chrono::steady_clock::duration ToDuration(const QJsonValue &value) {
    return std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::nanoseconds(static_cast<std::int64_t>(ToU64(value))));
}
QJsonArray Doubles(const std::vector<double> &values) {
    QJsonArray array;
    for (const double value : values) array.append(value);
    return array;
}
std::vector<double> ToDoubles(const QJsonValue &value) {
    std::vector<double> values;
    for (const QJsonValue &item : value.toArray()) values.push_back(item.toDouble());
    return values;
}
QJsonObject Settings(const OptionConfiguration &configuration) {
    QJsonObject settings;
    for (const auto &[key, value] : configuration.settings)
        settings.insert(QString::fromStdString(key), QString::fromStdString(value));
    return QJsonObject{{"id", QString::fromStdString(configuration.id)}, {"settings", settings}};
}
OptionConfiguration ToSettings(const QJsonValue &value) {
    const QJsonObject object = value.toObject();
    OptionConfiguration configuration;
    configuration.id = object.value("id").toString().toStdString();
    const QJsonObject settings = object.value("settings").toObject();
    for (auto it = settings.begin(); it != settings.end(); ++it)
        configuration.settings[it.key().toStdString()] = it.value().toString().toStdString();
    return configuration;
}
using Op = PhysicsSandboxCudaConditionOpcode;
using Source = PhysicsSandboxCudaConditionValue;
constexpr std::uint32_t kLastScalar = 0xfffffff0u, kLastVector = 0xfffffff1u, kLastRule = 0xfffffff2u;
constexpr qsizetype kMaxWireBytes = 1900000; // also fits the group relay's stored job ceiling
constexpr qsizetype kMaxInstructions = 2048, kMaxMetrics = 1024;
constexpr auto kMaxWindows = forevervalidator::experimental::PhysicsSandboxCudaMaximumConditionWindows;

[[noreturn]] void Bad(const char *what) { throw std::runtime_error(std::string("remote: ") + what); }
double Number(const QJsonValue &v, const char *what) {
    if (!v.isDouble() || !std::isfinite(v.toDouble())) Bad(what);
    return v.toDouble();
}
std::int64_t Integer(const QJsonValue &v, std::int64_t low, std::int64_t high, const char *what) {
    const auto n = Number(v, what);
    if (std::trunc(n) != n || n < static_cast<double>(low) || n > static_cast<double>(high)) Bad(what);
    return static_cast<std::int64_t>(n);
}
void CheckOptions(const QJsonValue &v) {
    if (!v.isObject()) Bad("missing option configuration");
    const auto o = v.toObject();
    if (!o.value("id").isString() || o.value("id").toString().isEmpty() ||
        !o.value("settings").isObject()) Bad("invalid option configuration");
    const auto settings = o.value("settings").toObject();
    for (auto it = settings.begin(); it != settings.end(); ++it)
        if (!it.value().isString()) Bad("an option setting is not text");
}
void CheckBody(const QJsonObject &o) {
    if (!o.value("backend").isString() || !o.value("calibrate").isBool() ||
        !o.value("modifiers").isArray() || !o.value("baseInputs").isArray()) Bad("missing or mistyped search fields");
    Integer(o.value("parallelSampleCount"), 0, UINT32_MAX, "invalid parallel sample count");
    const auto horizon = Integer(o.value("horizonMs"), kSearchTickDurationMs,
                                 kMaximumSimulationHorizonMs, "invalid search horizon");
    if (horizon % kSearchTickDurationMs) Bad("search horizon is not tick aligned");
    if (o.contains("map") && !o.value("map").isString()) Bad("invalid map fingerprint");
    if (o.contains("validationSeed")) Integer(o.value("validationSeed"), 0, UINT32_MAX, "invalid validation seed");
    CheckOptions(o.value("search"));
    CheckOptions(o.value("target"));
    for (const auto &v : o.value("modifiers").toArray()) CheckOptions(v);
    for (const auto &v : o.value("baseInputs").toArray()) {
        if (!v.isArray() || v.toArray().size() != 6) Bad("invalid base input shape");
        const auto row = v.toArray();
        const auto time = ToU64(row[0]);
        if (time > INT32_MAX || time % kSearchTickDurationMs != 0) Bad("invalid base input time");
        Integer(row[1], 0, static_cast<int>(PhysicsSandboxInputAction::TMUnlimiterKey2), "invalid base input action");
        Integer(row[2], 0, static_cast<int>(PhysicsSandboxInputValueKind::Analog), "invalid base value kind");
        Integer(row[3], 0, static_cast<int>(PhysicsSandboxSwitchState::NonCanonicalActive), "invalid base switch state");
        Integer(row[4], -65536, 65536, "invalid base analog");
        Integer(row[5], 0, UINT32_MAX, "invalid base source line");
    }
}
void CheckExtendedRestrictions(const SearchRequest &r) {
    // At this boundary the worker location is a transport property, not an
    // evaluation mode. Never turn off the per-backend, target or window checks.
    SearchRequest local = r;
    local.remoteDevice.clear();
    for (const char *why : {LastImprovementSearchRestriction(local), StuntPointsSearchRestriction(local)})
        if (why) throw std::invalid_argument(why);
}
using Instructions = std::vector<PhysicsSandboxCudaConditionInstruction>;

Instructions DecodeInstructionsV2(const QJsonValue &list, bool window) {
    if (!list.isArray() || list.toArray().size() > kMaxInstructions) Bad("invalid condition program size");
    Instructions result;
    for (const auto &v : list.toArray()) {
        const auto row = v.toArray();
        if (row.size() != 5) Bad("invalid condition instruction shape");
        const auto op = static_cast<std::uint32_t>(Integer(row[0], 0, UINT32_MAX, "unsupported condition opcode"));
        const auto source = static_cast<Source>(Integer(row[1], 0, static_cast<int>(Source::PreviousBodyAngularVelocity),
                                                       "unsupported condition source"));
        const bool marker = op == kLastRule, last = op == kLastScalar || op == kLastVector;
        if ((op > static_cast<std::uint32_t>(Op::MaxTicks) && !last && !marker) ||
            (window && (marker || last))) Bad("unsupported condition instruction or source");
        if (const char *why = release_search::HeldConditionOpcode(op)) throw std::invalid_argument(why);
        const auto code = static_cast<Op>(op);
        if (code == Op::CarTriggerDistance)
            Integer(row[2], -2, INT32_MAX - 1, "invalid checkpoint slot");
        if (!last && !marker && code >= Op::TicksAtLeast && source != Source::Position)
            Bad("invalid source for a reading of the latest ticks");
        // The native source table starts with the four body vectors and their
        // previous-tick versions. Scalar reads of those must name an axis.
        const bool vectorSource = source <= Source::PreviousAngularVelocity ||
                                  source == Source::BodyAngularVelocity || source == Source::PreviousBodyAngularVelocity;
        if (code == Op::Scalar || op == kLastScalar)
            Integer(row[2], vectorSource ? 1 : 0, vectorSource ? 3 : 0, "invalid scalar source component");
        if ((code == Op::Vector || op == kLastVector) && (!vectorSource ||
            Number(row[2], "invalid vector source component") != 0.0)) Bad("invalid vector source");
        if ((code == Op::Scalar || code == Op::Vector || code == Op::Previous) &&
            source >= Source::WheelShape0 && source <= Source::WheelShape3) Bad("wheel geometry is not a scalar");
        if (code == Op::Previous && vectorSource) Bad("invalid previous scalar source");
        if (code == Op::WheelShapeDistance && (source < Source::WheelShape0 || source > Source::WheelShape3))
            Bad("invalid wheel shape source");
        if (marker) Integer(row[2], 1, kMaxInstructions, "invalid accepted-car rule span");
        result.push_back({code, source, Number(row[2],"invalid operand x"), Number(row[3],"invalid operand y"),
                          Number(row[4],"invalid operand z")});
    }
    const auto validate = [](const Instructions &p) {
        if (const auto why = ValidateConditionInstructionTypes(p)) throw std::runtime_error("remote: " + *why);
    };
    if (window || !result.empty()) validate(result);
    for (std::size_t j = 0; j < result.size(); ++j) {
        if (static_cast<std::uint32_t>(result[j].opcode) != kLastRule) continue;
        const auto count = static_cast<std::size_t>(result[j].x);
        if (count > result.size() - j - 1) Bad("invalid accepted-car rule end");
        const auto first = result.begin() + static_cast<std::ptrdiff_t>(j + 1);
        validate(Instructions(first, first + static_cast<std::ptrdiff_t>(count)));
    }
    return result;
}
ConditionProgram DecodeConditionV2(const QJsonValue &v) {
    if (!v.isObject()) Bad("invalid condition");
    const auto o = v.toObject();
    ConditionProgram p;
    p.cuda.instructions = DecodeInstructionsV2(o.value("instructions"), false);
    const auto w = o.value("windows");
    if (!w.isArray() || w.toArray().size() > static_cast<qsizetype>(kMaxWindows)) Bad("invalid condition window count");
    std::uint32_t once = 0;
    for (const auto &item : w.toArray()) {
        const auto obj = item.toObject();
        if (!obj.value("once").isBool()) Bad("invalid condition window kind");
        const auto from = Integer(obj.value("fromMs"), 0, kMaximumSimulationHorizonMs, "invalid window start");
        const auto to = Integer(obj.value("toMs"), from, kMaximumSimulationHorizonMs, "invalid window end");
        // The script compiler allows millisecond endpoints between native ticks.
        // Preserve them; the judge tests from <= actual tick <= to.
        const bool hit = obj.value("once").toBool();
        if (hit) once |= 1u << p.cuda.windows.size();
        p.cuda.windows.push_back({hit, from, to, DecodeInstructionsV2(obj.value("instructions"), true)});
    }
    p.cuda.windowsMetBefore = static_cast<std::uint32_t>(Integer(o.value("windowsMetBefore"), 0, UINT32_MAX,
                                                                  "invalid once window mask"));
    if ((p.cuda.windowsMetBefore & ~once) != 0u) Bad("once window mask addresses a non-once window");
    p.cuda.lastImprovementTimeSeconds = Number(o.value("lastImprovement"), "invalid last improvement time");
    p.cuda.lastRestartTimeSeconds = Number(o.value("lastRestart"), "invalid restart time");
    const bool markers = std::any_of(p.cuda.instructions.begin(), p.cuda.instructions.end(), [](const auto &i) {
        return static_cast<std::uint32_t>(i.opcode) == kLastRule;
    });
    if (!p.RefreshTemporalMetadata()) Bad("too many readings of the latest ticks");
    if ((markers || p.UsesLastImprovementState()) && !p.BakeLastImprovementReferences(nullptr))
        Bad("invalid accepted-car rule structure");
    return p;
}
void CheckEvent(const QJsonArray &e) {
    if (e.size() != 5) Bad("invalid winner input");
    Integer(e[0], INT32_MIN, INT32_MAX, "invalid winner time");
    Integer(e[1], 0, static_cast<int>(PhysicsSandboxInputAction::TMUnlimiterKey2), "invalid winner action");
    Integer(e[2], 0, static_cast<int>(PhysicsSandboxInputValueKind::Analog), "invalid winner input kind");
    Integer(e[3], 0, static_cast<int>(PhysicsSandboxSwitchState::NonCanonicalActive), "invalid winner switch");
    Integer(e[4], INT32_MIN, INT32_MAX, "invalid winner analog");
}
// A best another machine reports: whole, its counts and sizes possible (a value that is no number is null in JSON,
// and read as 0 as before; its score is checked by simulating it).
void CheckLive(const QJsonObject &o) {
    Integer(o.value("source"), static_cast<int>(SearchWinnerSource::Baseline),
            static_cast<int>(SearchWinnerSource::Mutation), "invalid winner source");
    if (!o.value("inputs").isArray()) Bad("missing or invalid winner inputs");
    for (const auto *key : {"score", "timeMs"})
        if (!o.value(key).isDouble() && !o.value(key).isNull()) Bad("missing or invalid score");
    if (o.value("timeMs").toDouble() > kMaximumSimulationHorizonMs) Bad("invalid scoring time");
    for (const auto *key : {"objectives", "metrics"}) {
        const auto v = o.value(key);
        if (!v.isArray() || v.toArray().size() > kMaxMetrics) Bad("missing or oversized scoring vector");
        for (const auto &item : v.toArray())
            if (!item.isDouble() && !item.isNull()) Bad("invalid scoring value");
    }
}
void CheckScoring(const QJsonObject &o) {
    Integer(o.value("source"), static_cast<int>(SearchWinnerSource::Baseline),
            static_cast<int>(SearchWinnerSource::Mutation), "invalid winner source");
    if (!o.value("inputs").isArray()) Bad("missing or invalid winner inputs");
    for (const auto &item : o.value("inputs").toArray()) CheckEvent(item.toArray());
    Number(o.value("score"), "missing or invalid score");
    const auto time = Number(o.value("timeMs"), "missing or invalid scoring time");
    if (time < 0 || time > kMaximumSimulationHorizonMs || !o.value("description").isString())
        Bad("invalid scoring record");
    for (const auto *key : {"objectives", "metrics"}) {
        const auto v = o.value(key);
        if (!v.isArray() || v.toArray().size() > kMaxMetrics) Bad("missing or oversized scoring vector");
        for (const auto &item : v.toArray()) Number(item, "invalid scoring value");
    }
}

}  // namespace

QJsonArray EncodeEvents(const std::vector<SandboxInputEvent> &events) {
    QJsonArray array;
    for (const SandboxInputEvent &event : events) {
        array.append(QJsonArray{event.timeMs, static_cast<int>(event.action), static_cast<int>(event.value.kind),
                                static_cast<int>(event.value.switchState), event.value.analog});
    }
    return array;
}

std::vector<SandboxInputEvent> DecodeEvents(const QJsonArray &array) {
    std::vector<SandboxInputEvent> events;
    events.reserve(static_cast<std::size_t>(array.size()));
    for (const QJsonValue &value : array) {
        const QJsonArray item = value.toArray();
        CheckEvent(item);
        SandboxInputEvent event;
        event.timeMs = item.at(0).toInt();
        event.action = static_cast<PhysicsSandboxInputAction>(item.at(1).toInt());
        event.value.kind = static_cast<PhysicsSandboxInputValueKind>(item.at(2).toInt());
        event.value.switchState = static_cast<PhysicsSandboxSwitchState>(item.at(3).toInt());
        event.value.analog = item.at(4).toInt();
        events.push_back(event);
    }
    return events;
}

bool RequestNeedsExtendedSearch(const SearchRequest &r) {
    return RequestUsesExtendedSearchFamily(r);
}

QString ReplayFileName(const QString &replayName) {
    for (const QString &kind : {QStringLiteral(".Replay.Gbx"), QStringLiteral(".Challenge.Gbx")}) {
        if (replayName.endsWith(kind, Qt::CaseInsensitive)) return QStringLiteral("search") + kind;
    }
    return QStringLiteral("search.Gbx");
}

QJsonObject EncodeRequest(const SearchRequest &request) {
    if (const auto *reason = HeldSearchFeature(request)) throw std::invalid_argument(reason);
    const bool extended = RequestNeedsExtendedSearch(request);
    if (extended) CheckExtendedRestrictions(request);
    QJsonArray modifiers;
    for (const OptionConfiguration &modifier : request.modifiers) modifiers.append(Settings(modifier));
    QJsonArray commands;
    for (const ParsedInputCommand &command : request.baseInputCommands) {
        commands.append(QJsonArray{QString::number(command.userTimeMs), static_cast<int>(command.action),
                                   static_cast<int>(command.value.kind), static_cast<int>(command.value.switchState),
                                   command.value.analog, static_cast<double>(command.sourceLine)});
    }
    QJsonObject object{{"backend", QString::fromLatin1(PhysicsBackendId(request.backend).data(),
                                                       static_cast<int>(PhysicsBackendId(request.backend).size()))},
                       {"parallelSampleCount", static_cast<double>(request.parallelSampleCount)},
                       {"calibrate", request.calibrateCudaParallelSampleCount},
                       {"search", Settings(request.searchAlgorithm)},
                       {"modifiers", modifiers},
                       {"target", Settings(request.evaluationTarget)},
                       {"baseInputs", commands},
                       // (builds that still had approximate search require both)
                       {"approximate", false},
                       {"approximateTolerance", 1.0},
                       {"horizonMs", static_cast<double>(request.simulationHorizonMs)}};
    if (request.validationSeed) {
        object.insert("validationSeed", static_cast<double>(*request.validationSeed));
    }
    if (request.mapFingerprint) object.insert("map", QString::number(static_cast<quint64>(*request.mapFingerprint), 16));
    if (request.condition) {
        const auto encode = [extended](const std::vector<PhysicsSandboxCudaConditionInstruction> &list) {
            QJsonArray instructions;
            for (const PhysicsSandboxCudaConditionInstruction &instruction : list) {
                instructions.append(QJsonArray{extended ? static_cast<double>(static_cast<std::uint32_t>(instruction.opcode))
                                                        : static_cast<double>(static_cast<int>(instruction.opcode)),
                                               static_cast<int>(instruction.value),
                                               instruction.x, instruction.y, instruction.z});
            }
            return instructions;
        };
        QJsonArray windows;   // (always/once rules)
        for (const PhysicsSandboxCudaConditionWindow &window : request.condition->cuda.windows) {
            windows.append(QJsonObject{{"once", window.once},
                                       {"fromMs", static_cast<double>(window.fromMs)},
                                       {"toMs", static_cast<double>(window.toMs)},
                                       {"instructions", encode(window.instructions)}});
        }
        object.insert("condition",
                      QJsonObject{{"instructions", encode(request.condition->cuda.instructions)},
                                  {"windows", windows},
                                  {"lastImprovement", request.condition->cuda.lastImprovementTimeSeconds},
                                  {"lastRestart", request.condition->cuda.lastRestartTimeSeconds}});
    }
    if (!extended) return object;
    if (request.condition) {
        auto c = object.value("condition").toObject();
        c.insert("windowsMetBefore", static_cast<double>(request.condition->cuda.windowsMetBefore));
        object.insert("condition", c);
        (void)DecodeConditionV2(c);
    }
    CheckBody(object);
    QJsonObject wire{{"requestVersion", 2}, {"body", object}};
    if (QJsonDocument(wire).toJson(QJsonDocument::Compact).size() > kMaxWireBytes) Bad("extended request too large");
    return wire;
}

SearchRequest DecodeRequest(const QJsonObject &wire, const std::string &packDirectory,
                            const std::string &replayPath) {
    const bool extended = wire.contains("requestVersion");
    if (extended) {
        Integer(wire.value("requestVersion"), 2, 2, "unsupported search request version");
        if (!wire.value("body").isObject() || wire.size() != 2 ||
            QJsonDocument(wire).toJson(QJsonDocument::Compact).size() > kMaxWireBytes) Bad("invalid extended envelope");
    } else if (wire.contains("body")) Bad("unversioned extended envelope");
    const auto object = extended ? wire.value("body").toObject() : wire;
    if (extended) CheckBody(object);
    SearchRequest request(packDirectory, replayPath);
    const auto backend = ParsePhysicsBackend(object.value("backend").toString().toStdString());
    if (!backend) throw std::runtime_error("remote: unknown backend");
    request.backend = *backend;
    request.parallelSampleCount = static_cast<std::uint32_t>(object.value("parallelSampleCount").toDouble());
    request.calibrateCudaParallelSampleCount = object.value("calibrate").toBool();
    request.searchAlgorithm = ToSettings(object.value("search"));
    request.modifiers.clear();
    for (const QJsonValue &modifier : object.value("modifiers").toArray()) request.modifiers.push_back(ToSettings(modifier));
    request.evaluationTarget = ToSettings(object.value("target"));
    for (const QJsonValue &value : object.value("baseInputs").toArray()) {
        const QJsonArray item = value.toArray();
        if (item.size() != 6) throw std::runtime_error("remote: a base input is malformed");
        ParsedInputCommand command;
        command.userTimeMs = item.at(0).toString().toLongLong();
        command.action = static_cast<SandboxInputAction>(item.at(1).toInt());
        command.value.kind = static_cast<PhysicsSandboxInputValueKind>(item.at(2).toInt());
        command.value.switchState = static_cast<PhysicsSandboxSwitchState>(item.at(3).toInt());
        command.value.analog = item.at(4).toInt();
        command.sourceLine = static_cast<std::size_t>(item.at(5).toDouble());
        request.baseInputCommands.push_back(command);
    }
    request.simulationHorizonMs = static_cast<std::uint32_t>(object.value("horizonMs").toDouble());
    if (object.contains("validationSeed")) {
        request.validationSeed = static_cast<std::uint32_t>(object.value("validationSeed").toDouble());
    }
    if (object.contains("map")) {
        bool read = false;
        const quint64 number = object.value("map").toString().toULongLong(&read, 16);
        if (!read) throw std::runtime_error("remote: the map's fingerprint is malformed");
        request.mapFingerprint = number;
    }
    if (extended && object.contains("condition")) {
        request.condition = DecodeConditionV2(object.value("condition"));
    } else if (object.contains("condition")) {
        const QJsonObject condition = object.value("condition").toObject();
        ConditionProgram program;
        const auto decode = [](const QJsonArray &list) {
            std::vector<PhysicsSandboxCudaConditionInstruction> instructions;
            for (const QJsonValue &value : list) {
                const QJsonArray item = value.toArray();
                if (item.size() != 5) throw std::runtime_error("remote: a condition instruction is malformed");
                PhysicsSandboxCudaConditionInstruction instruction;
                const int opcode = item.at(0).toInt(-1);
                const int source = item.at(1).toInt(-1);
                if (const auto *reason = release_search::HeldConditionOpcode(static_cast<std::uint32_t>(opcode)))
                    throw std::invalid_argument(reason);
                if (opcode < 0 || opcode > static_cast<int>(PhysicsSandboxCudaConditionOpcode::Previous) ||
                    source < 0 || source > static_cast<int>(PhysicsSandboxCudaConditionValue::PreviousBodyAngularVelocity)) {
                    throw std::runtime_error("remote: unsupported condition instruction or source");
                }
                instruction.opcode = static_cast<PhysicsSandboxCudaConditionOpcode>(opcode);
                instruction.value = static_cast<PhysicsSandboxCudaConditionValue>(source);
                instruction.x = item.at(2).toDouble();
                instruction.y = item.at(3).toDouble();
                instruction.z = item.at(4).toDouble();
                instructions.push_back(instruction);
            }
            return instructions;
        };
        program.cuda.instructions = decode(condition.value("instructions").toArray());
        for (const QJsonValue &value : condition.value("windows").toArray()) {
            const QJsonObject window = value.toObject();
            program.cuda.windows.push_back({window.value("once").toBool(),
                                            static_cast<std::int64_t>(window.value("fromMs").toDouble()),
                                            static_cast<std::int64_t>(window.value("toMs").toDouble()),
                                            decode(window.value("instructions").toArray())});
        }
        program.cuda.lastImprovementTimeSeconds = condition.value("lastImprovement").toDouble();
        program.cuda.lastRestartTimeSeconds = condition.value("lastRestart").toDouble();
        if (!program.RefreshTemporalMetadata()) Bad("invalid window count");
        request.condition = std::move(program);
    }
    if (const auto *why = HeldSearchFeature(request)) throw std::invalid_argument(why);
    if (extended) CheckExtendedRestrictions(request);
    else if (RequestNeedsExtendedSearch(request) ||
             object.value("condition").toObject().contains("windowsMetBefore"))
        Bad("this search family requires a versioned request");
    return request;
}

QJsonObject EncodeShare(const SearchRunControl &control) {
    QJsonObject object{{"offset", U64(control.iterationIndexOffset)},
                       {"stride", U64(control.iterationIndexStride)},
                       {"improvementTimelines", control.sampleImprovementTimelines},
                       {"bestTimeline", control.sampleBestTimeline}};
    if (control.iterationLimit) object.insert("limit", U64(*control.iterationLimit));
    if (control.evaluationEndTimeLimitMs)
        object.insert("evaluationEndLimitMs", QString::number(*control.evaluationEndTimeLimitMs));
    return object;
}

void DecodeShare(const QJsonObject &object, SearchRunControl *control) {
    control->iterationIndexOffset = ToU64(object.value("offset"));
    control->iterationIndexStride = ToU64(object.value("stride"));
    control->sampleImprovementTimelines = object.value("improvementTimelines").toBool();
    control->sampleBestTimeline = object.value("bestTimeline").toBool();
    control->reuseLoadedSandbox = false;
    if (object.contains("limit")) control->iterationLimit = ToU64(object.value("limit"));
    if (object.contains("evaluationEndLimitMs"))
        control->evaluationEndTimeLimitMs = object.value("evaluationEndLimitMs").toString().toLongLong();
}

QJsonObject EncodeLive(const SearchLiveUpdate &live) {
    QJsonObject object{{"source", static_cast<int>(live.winnerSource)},
                       {"mutationCount", U64(live.winningMutationCount)},
                       {"score", live.bestScore},
                       {"timeMs", live.bestEvaluationTimeMs},
                       {"description", QString::fromStdString(live.bestEvaluationDescription)},
                       {"inputs", EncodeEvents(live.bestInputs)},
                       {"iterations", U64(live.iterations)},
                       {"evaluatorCalls", U64(live.evaluatorCalls)},
                       {"improvements", U64(live.mutationImprovementCount)},
                       {"mutations", U64(live.totalMutationCount)},
                       {"elapsed", Duration(live.elapsed)},
                       {"objectives", Doubles(live.objectiveScores)},
                       {"metrics", Doubles(live.metricValues)}};
    if (live.winningIterationIndex) object.insert("iteration", U64(*live.winningIterationIndex));
    if (live.lastImprovementElapsed) object.insert("lastImprovement", Duration(*live.lastImprovementElapsed));
    return object;
}

SearchLiveUpdate DecodeLive(const QJsonObject &object) {
    CheckLive(object);
    SearchLiveUpdate live;
    live.winnerSource = static_cast<SearchWinnerSource>(object.value("source").toInt());
    live.winningMutationCount = static_cast<std::size_t>(ToU64(object.value("mutationCount")));
    live.bestScore = object.value("score").toDouble();
    live.bestEvaluationTimeMs = object.value("timeMs").toDouble();
    live.bestEvaluationDescription = object.value("description").toString().toStdString();
    live.bestInputs = DecodeEvents(object.value("inputs").toArray());
    live.iterations = ToU64(object.value("iterations"));
    live.evaluatorCalls = ToU64(object.value("evaluatorCalls"));
    live.mutationImprovementCount = ToU64(object.value("improvements"));
    live.totalMutationCount = ToU64(object.value("mutations"));
    live.elapsed = ToDuration(object.value("elapsed"));
    live.objectiveScores = ToDoubles(object.value("objectives"));
    live.metricValues = ToDoubles(object.value("metrics"));
    if (object.contains("iteration")) live.winningIterationIndex = ToU64(object.value("iteration"));
    if (object.contains("lastImprovement")) live.lastImprovementElapsed = ToDuration(object.value("lastImprovement"));
    return live;
}

QJsonObject EncodeResult(const SearchResult &result, bool extendedScoring) {
    QJsonObject object{{"source", static_cast<int>(result.winnerSource)},
                       {"mutationCount", U64(result.winningMutationCount)},
                       {"score", result.bestScore},
                       {"timeMs", result.bestEvaluationTimeMs},
                       {"description", QString::fromStdString(result.bestEvaluationDescription)},
                       {"inputs", EncodeEvents(result.bestInputs)},
                       {"iterations", U64(result.iterations)},
                       {"evaluatorCalls", U64(result.evaluatorCalls)},
                       {"improvements", U64(result.mutationImprovementCount)},
                       {"mutations", U64(result.totalMutationCount)},
                       {"elapsed", Duration(result.elapsed)},
                       {"objectives", Doubles(result.objectiveScores)},
                       {"metrics", Doubles(result.metricValues)}};
    if (result.winningIterationIndex) object.insert("iteration", U64(*result.winningIterationIndex));
    if (result.lastImprovementElapsed) object.insert("lastImprovement", Duration(*result.lastImprovementElapsed));
    if (extendedScoring) {
        CheckScoring(object);
        if (const auto &w=result.windowClock) {
            if (w->tooLong || w->observations.empty()) Bad("attempt clock exceeds receipt limit or has no observations");
            QJsonArray rows;
            for (const auto &v : w->observations) rows.append(QJsonArray{static_cast<double>(v.first),v.second});
            object.insert("windowClockV1",QJsonObject{{"ordinal",U64(w->ordinal)},{"restart",w->restart},
                {"improvement",w->improvement},{"batch",w->batch},{"rows",rows}});
        }
        object.insert("scoringVersion", 2);
        // Keep the full envelope below the relay message budget rather than
        // sending an oversize result and leaving a remote search waiting.
        if (result.windowClock && QJsonDocument(object).toJson(QJsonDocument::Compact).size()>240*1024)
            Bad("attempt clock exceeds the remote receipt size limit");
    }
    return object;
}

RemoteOutcome DecodeResult(const QJsonObject &object, bool requireExtendedScoring) {
    RemoteOutcome result;
    if (object.contains("scoringVersion") || requireExtendedScoring) {
        Integer(object.value("scoringVersion"), 2, 2, "missing or unsupported result scoring version");
        CheckScoring(object);
        result.bestEvaluationTimeMs = object.value("timeMs").toDouble();
        result.bestEvaluationDescription = object.value("description").toString().toStdString();
        result.objectiveScores = ToDoubles(object.value("objectives"));
        result.metricValues = ToDoubles(object.value("metrics"));
        result.hasScoringMetadata = true;
        if (object.contains("windowClockV1")) {
            const auto o=object["windowClockV1"].toObject(); const auto rows=o["rows"].toArray();
            if (!o["batch"].isBool() || !o["rows"].isArray() || rows.isEmpty() ||
                rows.size()>static_cast<qsizetype>(WindowClockEvidence::kMaxSamples)) Bad("invalid attempt-clock receipt");
            auto w=std::make_shared<WindowClockEvidence>(); w->ordinal=ToU64(o["ordinal"]);
            w->batch=o["batch"].toBool(); w->restart=Number(o["restart"],"invalid restart clock");
            w->improvement=Number(o["improvement"],"invalid improvement clock");
            if(w->batch && rows.size()!=1) Bad("invalid constant batch clock");
            for(const auto &row:rows) {
                const auto a=row.toArray();
                if(!row.isArray() || a.size()!=2) Bad("invalid clock observation");
                const auto tick=static_cast<std::uint32_t>(Integer(a[0],0,kMaximumSimulationHorizonMs,"invalid observation tick"));
                if((w->batch && tick!=0u) || (!w->observations.empty() && w->observations.back().first>=tick))
                    Bad("invalid attempt clock tick order");
                w->observations.emplace_back(tick,Number(a[1],"invalid native clock"));
            }
            result.windowClock=std::move(w);
        }
    }
    result.winnerSource = static_cast<SearchWinnerSource>(object.value("source").toInt());
    result.winningMutationCount = static_cast<std::size_t>(ToU64(object.value("mutationCount")));
    result.bestScore = object.value("score").toDouble();
    result.bestInputs = DecodeEvents(object.value("inputs").toArray());
    result.iterations = ToU64(object.value("iterations"));
    result.evaluatorCalls = ToU64(object.value("evaluatorCalls"));
    result.mutationImprovementCount = ToU64(object.value("improvements"));
    result.totalMutationCount = ToU64(object.value("mutations"));
    result.elapsed = ToDuration(object.value("elapsed"));
    if (object.contains("iteration")) result.winningIterationIndex = ToU64(object.value("iteration"));
    if (object.contains("lastImprovement")) result.lastImprovementElapsed = ToDuration(object.value("lastImprovement"));
    return result;
}

}  // namespace forevertas::app::remote
