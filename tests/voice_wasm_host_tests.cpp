// Voice module host: load checks, limits, faults, fallback chain, signatures.
// Test modules: tests/voice_wasm/test_module.c (built by tests/voice_wasm/build-test-modules.sh).
#include "app/voice_wasm_host.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdio>
#include <memory>

using namespace forevertas::app;

namespace {

int failures = 0;
constexpr std::int64_t kPinnedFuel = 16860;  // measured on Linux; Windows must give the same

void check(bool ok, const char *what, const QString &detail = {})
{
    std::printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what, detail.isEmpty() ? "" : ": ", qPrintable(detail));
    if (!ok) ++failures;
}

QByteArray moduleBytes(const char *name)
{
    QFile f(QStringLiteral(FOREVERTAS_VOICE_WASM_TEST_DIR "/%1.wasm").arg(QLatin1String(name)));
    if (!f.open(QIODevice::ReadOnly)) {
        std::printf("FAIL cannot read %s\n", qPrintable(f.fileName()));
        ++failures;
        return {};
    }
    return f.readAll();
}

QByteArray capabilities(bool withMap)
{
    // viewer.seek takes the one argument the test module answers with ({"event": "finish"}).
    QJsonArray caps{QJsonObject{{"name", "viewer.seek"}, {"safety", "view"}, {"undo", "none"},
                                {"args", QJsonArray{QJsonObject{{"name", "event"}, {"type", "enum"},
                                                                {"values", QJsonArray{"finish", "start"}}, {"required", false}}}}}};
    if (withMap) caps.append(QJsonObject{{"name", "map.open"}, {"safety", "view"}, {"undo", "none"}, {"args", QJsonArray{}}});
    return QJsonDocument(QJsonObject{{"schema", "forevertas.capabilities/1"}, {"app_version", "0.5.0"}, {"interface", 1},
                                     {"capabilities", caps}})
        .toJson(QJsonDocument::Compact);
}

QByteArray request(const QString &transcript, const QString &id = QStringLiteral("r-1"))
{
    return QJsonDocument(QJsonObject{{"interface", 1}, {"id", id}, {"context_revision", 42}, {"transcript", transcript},
                                     {"final", true}, {"context", QJsonObject{}}})
        .toJson(QJsonDocument::Compact);
}

std::unique_ptr<VoiceModule> load(const QByteArray &wasm, VoiceModule::LoadResult *r, bool withMap = false,
                                  const VoiceResponseValidator &validator = {})
{
    return VoiceModule::load(wasm, capabilities(withMap), validator, r);
}

void expectRejected(const char *name, const QByteArray &wasm, const char *reasonPart, bool withMap = false)
{
    VoiceModule::LoadResult r;
    auto m = load(wasm, &r, withMap);
    const bool ok = !m && !r.ok && r.reason.contains(QLatin1String(reasonPart));
    check(ok, name, r.reason);
}

// Inserts a start section (function 0) after the export section: modules may not have one.
QByteArray withStartSection(const QByteArray &wasm)
{
    qsizetype pos = 8;
    while (pos < wasm.size()) {
        const int id = static_cast<quint8>(wasm[pos]);
        qsizetype p = pos + 1;
        quint32 size = 0;
        for (int shift = 0;; shift += 7) {
            const auto b = static_cast<quint8>(wasm[p++]);
            size |= quint32(b & 0x7f) << shift;
            if (!(b & 0x80)) break;
        }
        const qsizetype next = p + size;
        if (id == 7) {
            QByteArray out = wasm.left(next);
            out.append(QByteArray("\x08\x01\x00", 3));
            out.append(wasm.mid(next));
            return out;
        }
        pos = next;
    }
    return {};
}

void testHash()
{
    check(sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256");
}

void testGoodModule()
{
    VoiceModule::LoadResult r;
    QElapsedTimer t;
    t.start();
    auto m = load(moduleBytes("good"), &r);
    check(m && r.ok, "good module loads", r.reason);
    if (!m) return;
    std::printf("     load + self-test %lld ms, init fuel %lld, case max fuel %lld\n", static_cast<long long>(t.elapsed()),
                static_cast<long long>(r.selftest.initFuel), static_cast<long long>(r.selftest.maxFuel));
    check(r.info.version == QLatin1String("0.0.1-test") && r.info.required == QStringList{"viewer.seek"}, "fv_info read");
    check(r.selftest.cases == 4 && r.selftest.ran == 4 && r.selftest.passed == 4 && r.selftest.skipped == 0, "self-test 4/4",
          QStringLiteral("%1 cases %2 ran %3 passed").arg(r.selftest.cases).arg(r.selftest.ran).arg(r.selftest.passed));
    check(r.sha256 == sha256Hex(moduleBytes("good")), "sha256 reported");

    VoiceAnswer a = m->understand(request(QStringLiteral("seek to the finish")));
    check(a.ok() && a.response.value("kind") == "program" && a.response.value("id") == "r-1"
              && a.response.value("context_revision") == 42,
          "program answer", a.error);
    // Fuel is an instruction count: the same on every CPU and OS for the same module and request.
    std::printf("     fuel for 'seek to the finish': %lld (%lld us)\n", static_cast<long long>(a.fuel), static_cast<long long>(a.elapsedUs));
    check(a.fuel == kPinnedFuel, "fuel pinned", QString::number(a.fuel));
    VoiceAnswer b = m->understand(request(QStringLiteral("seek to the finish")));
    check(b.ok() && b.fuel == a.fuel && b.response == a.response, "same request, same answer and fuel");

    auto expectFault = [&](const char *what, const QString &transcript, VoiceWasmCall::Status status, const char *part) {
        VoiceAnswer x = m->understand(request(transcript));
        check(!x.ok() && x.status == status && x.error.contains(QLatin1String(part)), what, x.error);
        VoiceAnswer y = m->understand(request(QStringLiteral("seek to the finish")));
        check(y.ok() && y.response == a.response && y.fuel == a.fuel, "  next request answered as before", y.error);
    };
    expectFault("trap = no answer", "@trap", VoiceWasmCall::Status::Trap, "unreachable");
    QElapsedTimer loop;
    loop.start();
    expectFault("endless loop stops at the fuel limit", "@loop", VoiceWasmCall::Status::Fuel, "instruction limit");
    std::printf("     endless loop stopped after %lld ms\n", static_cast<long long>(loop.elapsed()));
    expectFault("broken JSON", "@bad", VoiceWasmCall::Status::BadResult, "JSON");
    expectFault("null result", "@zero", VoiceWasmCall::Status::BadResult, "empty result");
    expectFault("result outside memory", "@outside", VoiceWasmCall::Status::BadResult, "outside");
    expectFault("result over 64 KiB", "@huge", VoiceWasmCall::Status::BadResult, "limit");
    expectFault("id not echoed", "@noid", VoiceWasmCall::Status::BadResult, "id does not echo");
    expectFault("program without steps", "@nosteps", VoiceWasmCall::Status::BadResult, "0 steps");
    VoiceAnswer g = m->understand(request(QStringLiteral("@grow")));
    check(g.ok() && g.response.value("kind") == "none", "memory growth stops at the declared maximum", g.error);
    VoiceAnswer big = m->understand(request(QString(300 * 1024, QLatin1Char('a'))));
    check(!big.ok() && big.error.contains(QLatin1String("limit")), "request over 256 KiB refused", big.error);
    // The app's own limit, not the module's fault: it keeps its state and is never skipped for it.
    const int faults = m->faults();
    for (int i = 0; i < 4; ++i) m->understand(request(QString(300 * 1024, QLatin1Char('a'))));
    check(m->faults() == faults, "a request over the limit is not a fault of the module", QString::number(m->faults()));
    VoiceModuleChain chain;
    VoiceModule::LoadResult fresh;
    chain.setEntries({{QStringLiteral("bundled"), std::shared_ptr<VoiceModule>(load(moduleBytes("good"), &fresh).release())}});
    for (int i = 0; i < 4; ++i) chain.understand(request(QString(300 * 1024, QLatin1Char('a'))));
    VoiceAnswer after = chain.understand(request(QStringLiteral("seek to the finish")));
    check(after.ok() && after.fuel == a.fuel, "requests over the limit do not turn the modules off", after.error);
}

// A request that is too complex is not the module's fault, however often; everything else still is.
void testFuelStops()
{
    VoiceModule::LoadResult r;
    std::shared_ptr<VoiceModule> m(load(moduleBytes("good"), &r).release());
    std::shared_ptr<VoiceModule> second(load(moduleBytes("good"), &r).release());
    check(m && second, "fuel stop modules load", r.reason);
    if (!m || !second) return;
    VoiceModuleChain chain;
    chain.setEntries({{QStringLiteral("selected"), m}, {QStringLiteral("bundled"), second}});
    for (int i = 0; i < 4; ++i) {
        const VoiceAnswer x = chain.understand(request(QStringLiteral("@loop")));
        check(!x.ok() && x.status == VoiceWasmCall::Status::Fuel, "chain: a request out of fuel says so", x.error);
    }
    check(m->faults() == 0 && second->faults() == 0, "fuel stops are no faults", QString::number(m->faults()));
    const VoiceAnswer after = chain.understand(request(QStringLiteral("seek to the finish")));
    check(after.ok() && after.module == QLatin1String("selected") && after.fuel == kPinnedFuel,
          "the selected module still answers after four fuel stops", after.error);
    int expected = 0;
    for (const char *broken : {"@trap", "@bad", "@outside"}) {
        chain.understand(request(QLatin1String(broken)));
        check(m->faults() == ++expected, "a trap or a bad answer still counts", QString::number(m->faults()));
    }
    const VoiceAnswer skipped = chain.understand(request(QStringLiteral("seek to the finish")));
    check(!skipped.ok(), "modules with 3 real faults are still skipped", skipped.module);
}

// Neither is a program of more steps than one request may have; one that is broken as well still is.
void testTooManySteps()
{
    VoiceModule::LoadResult r;
    std::shared_ptr<VoiceModule> m(load(moduleBytes("many_steps"), &r).release());
    check(m != nullptr, "module with long programs loads", r.reason);
    if (!m) return;
    VoiceModuleChain chain;
    chain.setEntries({{QStringLiteral("bundled"), m}});
    for (int i = 0; i < 4; ++i) {
        const VoiceAnswer x = chain.understand(request(QStringLiteral("@many")));
        check(!x.ok() && x.status == VoiceWasmCall::Status::TooManySteps && x.response.isEmpty() &&
                  x.error.contains(QLatin1String("17 steps")),
              "a program of 17 steps is refused and says so", x.error);
    }
    check(m->faults() == 0, "a program over the step limit is no fault", QString::number(m->faults()));
    const VoiceAnswer after = chain.understand(request(QStringLiteral("seek to the finish")));
    check(after.ok(), "the module still answers after four of them", after.error);
    const VoiceAnswer broken = chain.understand(request(QStringLiteral("@mangled")));
    check(broken.status == VoiceWasmCall::Status::BadResult && m->faults() == 1, "a long program that is malformed still counts", broken.error);
    chain.understand(request(QStringLiteral("@nosteps")));
    check(m->faults() == 2, "a program without steps still counts", QString::number(m->faults()));
}

void testRejections()
{
    const QByteArray good = moduleBytes("good");
    expectRejected("empty file", QByteArray(), "not a WebAssembly");
    expectRejected("truncated module", good.left(good.size() / 2), "");
    QByteArray flipped = good;
    flipped[good.size() / 3] = char(flipped[good.size() / 3] ^ 0x5a);
    {
        VoiceModule::LoadResult r;
        auto m = load(flipped, &r);
        check(!m || r.sha256 != sha256Hex(good), "changed byte: rejected or at least a different sha256", r.reason);
    }
    expectRejected("start section", withStartSection(good), "start function");
    expectRejected("imports", moduleBytes("import"), "imports");
    expectRejected("no memory maximum", moduleBytes("no_max"), "maximum");
    expectRejected("memory maximum 64 MiB", moduleBytes("big_max"), "memory maximum");
    expectRejected("wrong export signature", moduleBytes("bad_signature"), "wrong signature");
    expectRejected("missing export", moduleBytes("no_selftest"), "missing export fv_selftest");
    expectRejected("interface 2", moduleBytes("interface2"), "interface 2");
    expectRejected("requires a missing capability", moduleBytes("requires_missing"), "time.travel");
    expectRejected("fv_init refuses", moduleBytes("init_refuses"), "fv_init refused");
    expectRejected("failing self-test case", moduleBytes("selftest_fails"), "self-test case 4");
    expectRejected("state between requests", moduleBytes("stateful"), "state between requests");
    expectRejected("too many skipped self-test cases", moduleBytes("selftest_optional"), "90%");
    // A self-test answer that matches its own expectation but that the app validator refuses (an
    // argument viewer.seek does not have): refused with no validator given, so every load path
    // (the app, a standalone check) refuses it.
    expectRejected("self-test answer the app validator refuses", moduleBytes("selftest_invalid"),
                   "rejected by the app validator");
    {
        // ...and an answer like it at run time is a fault, answered by the next module in the chain.
        VoiceModule::LoadResult goodResult;
        std::shared_ptr<VoiceModule> first(load(moduleBytes("good"), &goodResult).release());
        std::shared_ptr<VoiceModule> second(load(moduleBytes("good"), &goodResult).release());
        VoiceModuleChain chain;
        chain.setEntries({{QStringLiteral("selected"), first}, {QStringLiteral("bundled"), second}});
        const VoiceAnswer answer = chain.understand(request(QStringLiteral("jump @invalid")));
        check(!answer.ok() && answer.error.contains(QLatin1String("rejected by the app validator")),
              "an invalid answer at run time is refused by every module", answer.error);
    }
    VoiceModule::LoadResult r;
    check(load(moduleBytes("selftest_optional"), &r, true) && r.ok, "optional capability present: loads", r.reason);
    check(load(moduleBytes("initialize"), &r) && r.ok, "_initialize runs before fv_init", r.reason);
    VoiceResponseValidator refuseAll = [](const QJsonObject &response, const QJsonObject &) {
        return response.value("kind") == "program" ? QStringLiteral("not today") : QString();
    };
    check(!VoiceModule::load(good, capabilities(false), refuseAll, &r) && r.reason.contains(QLatin1String("rejected by the app")),
          "app validator rejects a self-test answer", r.reason);
    check(!VoiceModule::load(good, "{", {}, &r) && r.reason.contains(QLatin1String("capabilities")), "broken capabilities",
          r.reason);
}

void testChain()
{
    VoiceModule::LoadResult r1, r2;
    std::shared_ptr<VoiceModule> selected(load(moduleBytes("traps_on_start"), &r1).release());
    std::shared_ptr<VoiceModule> bundled(load(moduleBytes("good"), &r2).release());
    check(selected && bundled, "chain modules load", r1.reason + r2.reason);
    if (!selected || !bundled) return;
    VoiceModuleChain chain;
    chain.setEntries({{QStringLiteral("0.5.1"), selected}, {QStringLiteral("bundled"), bundled}});
    VoiceAnswer a = chain.understand(request(QStringLiteral("seek to the finish")));
    check(a.ok() && a.module == QLatin1String("0.5.1"), "chain: the selected module answers", a.module);
    for (int i = 0; i < 3; ++i) {
        VoiceAnswer b = chain.understand(request(QStringLiteral("seek to the start")));
        check(b.ok() && b.module == QLatin1String("bundled") && b.error.contains(QLatin1String("0.5.1")),
              "chain: a trap falls back to the next module with the same request", b.module + QLatin1String(" / ") + b.error);
    }
    check(selected->faults() == 3, "chain: faults counted", QString::number(selected->faults()));
    VoiceAnswer c = chain.understand(request(QStringLiteral("seek to the finish")));
    check(c.ok() && c.module == QLatin1String("bundled") && c.error.isEmpty(), "chain: after 3 faults the module is skipped",
          c.module);
    VoiceModuleChain rejecting;
    rejecting.setEntries({{QStringLiteral("bundled"), bundled}});
    VoiceAnswer d = rejecting.understand(request(QStringLiteral("seek to the finish")),
                                         [](const QJsonObject &, const QJsonObject &) { return QStringLiteral("unknown capability"); });
    check(!d.ok() && d.error.contains(QLatin1String("rejected by the app")), "chain: app rejection = no action", d.error);
}


}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    std::printf("host %s\n", qPrintable(voice_wasm::hostVersion()));
    testHash();
    testGoodModule();
    testFuelStops();
    testTooManySteps();
    testRejections();
    testChain();
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
