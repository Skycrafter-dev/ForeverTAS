// The app's own check of voice modules (src/app/voice_module_check.*): the same validator as every
// other answer path runs on the self-test answers, with this app's real action surface.
#include "app/action_surface.h"
#include "app/voice_module_check.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryFile>

#include <cstdio>

using namespace forevertas::app;

namespace {

int failures = 0;

void check(bool ok, const char *what, const QString &detail = {})
{
    std::printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what, detail.isEmpty() ? "" : ": ", qPrintable(detail));
    if (!ok) ++failures;
}

QString modulePath(const char *name)
{
    return QStringLiteral(FOREVERTAS_VOICE_WASM_TEST_DIR "/%1.wasm").arg(QLatin1String(name));
}

QByteArray moduleBytes(const char *name)
{
    QFile f(modulePath(name));
    if (!f.open(QIODevice::ReadOnly)) {
        check(false, "read test module", f.fileName());
        return {};
    }
    return f.readAll();
}

}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString version = QStringLiteral("0.5.0-test");
    check(FindCapability(QStringLiteral("app.viewer.play")) != nullptr, "the surface has app.viewer.play");

    VoiceModule::LoadResult r;
    check(LoadVoiceModuleForApp(moduleBytes("app_good"), version, &r) && r.ok, "a module whose self-test the app accepts loads",
          r.reason);

    // cc-fvw's fault module: a self-test case answers a program the app refuses (unknown argument).
    const QByteArray invalid = moduleBytes("app_invalid");
    check(!LoadVoiceModuleForApp(invalid, version, &r) && r.reason.contains(QLatin1String("rejected by the app"))
              && r.reason.contains(QLatin1String("speed")),
          "a self-test answer the app refuses = module rejected", r.reason);
    // The host itself checks every self-test answer with the capabilities document: no loader can skip it.
    check(VoiceModule::load(invalid, VoiceCapabilitiesBytes(version), {}, &r) == nullptr, "the host alone refuses it too", r.reason);
    // Closing: a check told to stop ends before its next self-test case and accepts nothing.
    {
        const std::atomic<bool> stop{true};
        voice_wasm::setCheckStop(&stop);
        VoiceModule::LoadResult stopped;
        const bool loaded = VoiceModule::load(moduleBytes("app_good"), VoiceCapabilitiesBytes(version), {}, &stopped) != nullptr;
        voice_wasm::setCheckStop(nullptr);
        check(!loaded && stopped.reason.contains(QLatin1String("stopped")) && stopped.selftest.ran == 0,
              "a stopped check runs no case and accepts nothing", stopped.reason);
        VoiceModule::LoadResult again;
        check(VoiceModule::load(moduleBytes("app_good"), VoiceCapabilitiesBytes(version), {}, &again) != nullptr,
              "the same module passes when nothing stops the check", again.reason);
    }

    check(!LoadVoiceModuleForApp(moduleBytes("good"), version, &r) && r.reason.contains(QLatin1String("viewer.seek")),
          "a module requiring a capability this app lacks is rejected", r.reason);

    // --check-voice-module runs the same path.
    check(RunVoiceModuleCheck({modulePath("app_good")}, version) == 0, "--check-voice-module accepts the good module");
    check(RunVoiceModuleCheck({modulePath("app_invalid")}, version) == 1, "--check-voice-module rejects the invalid module");
    QTemporaryFile requests;
    check(requests.open(), "requests file");
    requests.write("app play\nhello\napp play fast\n");
    requests.close();
    check(RunVoiceModuleCheck({modulePath("app_good"), requests.fileName()}, version) == 1,
          "--check-voice-module: an answer the app refuses fails the run");

    std::printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
