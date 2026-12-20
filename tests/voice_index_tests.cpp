// The voice module index: signature, entries, versions, and which module the
// app picks (docs/VOICE_MODULES.md). The key pair is made here from a fixed
// test seed; it is never the release key.
#include "app/voice_index.h"

#include "monocypher-ed25519.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <iostream>

using namespace forevertas::app;

namespace {
int failures = 0;
void Check(bool ok, const QString &what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what.toStdString() << "\n";
    }
}

struct Keys {
    QByteArray secret, pub;
};
Keys TestKeys(char fill) {
    uint8_t seed[32], secret[64], pub[32];
    std::fill(std::begin(seed), std::end(seed), static_cast<uint8_t>(fill));
    crypto_ed25519_key_pair(secret, pub, seed);
    return {QByteArray(reinterpret_cast<const char *>(secret), 64), QByteArray(reinterpret_cast<const char *>(pub), 32)};
}
QByteArray Sign(const Keys &k, const QByteArray &data) {
    uint8_t sig[64];
    crypto_ed25519_sign(sig, reinterpret_cast<const uint8_t *>(k.secret.constData()),
                        reinterpret_cast<const uint8_t *>(data.constData()), static_cast<size_t>(data.size()));
    return QByteArray(reinterpret_cast<const char *>(sig), 64).toBase64();
}
QJsonObject Entry(const QString &version, const QString &minApp, QStringList requires_ = {}, int interfaceVersion = 1) {
    return {{"version", version}, {"interface", interfaceVersion}, {"min_app", minApp},
            {"sha256", QString(64, QLatin1Char(version.at(0).isDigit() ? 'a' : 'b'))}, {"size", 300000},
            {"url", QStringLiteral("https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/forevertas-voice-%1.wasm").arg(version)},
            {"requires", QJsonArray::fromStringList(requires_)}, {"changelog", "Better numbers."}, {"selftest", QJsonObject{{"cases", 250}}}};
}
QByteArray Index(qint64 serial, QJsonArray modules) {
    return QJsonDocument(QJsonObject{{"schema", "forevertas.voice-index/1"}, {"serial", serial}, {"modules", modules}})
            .toJson(QJsonDocument::Compact);
}
}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    // voice_sign_tests.py: an index signed by packaging/voice/voice-sign.py
    // checks here too (--check INDEX PUBKEY_BASE64; the signature is INDEX.sig).
    if (argc == 4 && QByteArray(argv[1]) == "--check") {
        QFile index(QString::fromLocal8Bit(argv[2])), sig(QString::fromLocal8Bit(argv[2]) + ".sig");
        if (!index.open(QIODevice::ReadOnly) || !sig.open(QIODevice::ReadOnly)) return 2;
        QString why;
        const auto ok = ParseSignedVoiceIndex(index.readAll(), sig.readAll(), QByteArray::fromBase64(argv[3]), &why);
        std::cout << (ok ? "index accepted" : "index refused: " + why.toStdString()) << "\n";
        return ok ? 0 : 1;
    }
    const auto keys = TestKeys(7), other = TestKeys(9);
    QString problem;

    // Versions.
    Check(CompareVoiceVersions("0.5.0", "0.5.1") < 0, "0.5.0 < 0.5.1");
    Check(CompareVoiceVersions("0.5.0-preview.2", "0.5.0") < 0, "a pre-release sorts before its release");
    Check(CompareVoiceVersions("0.5.0-preview.10", "0.5.0-preview.9") > 0, "numeric pre-release parts compare as numbers");
    Check(CompareVoiceVersions("1.0.0", "0.10.0") > 0, "1.0.0 > 0.10.0");
    Check(CompareVoiceVersions("0.5.0", "0.5.0") == 0, "equal");

    // URLs: only ForeverTAS-Voice's release files, over HTTPS.
    Check(VoiceModuleUrlAllowed("https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/m.wasm"), "release url");
    for (const char *bad : {"http://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/m.wasm",
                            "https://github.com/Skycrafter-dev/ForeverTAS/releases/download/voice-modules/m.wasm",
                            "https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/m.exe",
                            "https://evil.example/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/m.wasm",
                            "https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/x/../m.wasm",
                            "https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/m.wasm?x=1",
                            "https://user@github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/m.wasm"})
        Check(!VoiceModuleUrlAllowed(QString::fromLatin1(bad)), QStringLiteral("refused url ") + QString::fromLatin1(bad));

    // A good index; entries come back newest first.
    const auto good = Index(3, {Entry("0.5.0-preview.1", "0.5.0"), Entry("0.5.2", "0.5.1", {"viewer.seek"}), Entry("0.5.1", "0.5.0")});
    const auto parsed = ParseSignedVoiceIndex(good, Sign(keys, good), keys.pub, &problem);
    Check(parsed.has_value(), "good index: " + problem);
    if (parsed) {
        Check(parsed->serial == 3, "serial");
        Check(parsed->modules.size() == 3 && parsed->modules[0].version == "0.5.2" && parsed->modules[2].version == "0.5.0-preview.1",
              "newest first");
        Check(parsed->modules[0].requires_ == QStringList{"viewer.seek"} && parsed->modules[0].selftestCases == 250, "fields");
    }

    // Signature: another key, a changed byte, a bad signature, no key.
    Check(!ParseSignedVoiceIndex(good, Sign(other, good), keys.pub, &problem), "another key's signature is refused");
    auto changed = good;
    changed[changed.indexOf("0.5.1")] = '1';
    Check(!ParseSignedVoiceIndex(changed, Sign(keys, good), keys.pub, &problem), "a changed index is refused");
    Check(!ParseSignedVoiceIndex(good, "AAAA", keys.pub, &problem), "a short signature is refused");
    Check(!ParseSignedVoiceIndex(good, "not base64!", keys.pub, &problem), "a non-base64 signature is refused");
    Check(!ParseSignedVoiceIndex(good, Sign(keys, good), QByteArray(), &problem), "no key: no index");

    // Signed but malformed: one bad entry rejects the whole index.
    auto signedBad = [&](const QByteArray &bytes) { return !ParseSignedVoiceIndex(bytes, Sign(keys, bytes), keys.pub, &problem); };
    auto badUrl = Entry("0.5.3", "0.5.0");
    badUrl["url"] = "https://github.com/Skycrafter-dev/ForeverTAS/releases/download/voice-modules/m.wasm";
    auto bigEntry = Entry("0.5.3", "0.5.0");
    bigEntry["size"] = kVoiceModuleMaxSize + 1;
    auto badHash = Entry("0.5.3", "0.5.0");
    badHash["sha256"] = "ABC";
    Check(signedBad(Index(3, {Entry("0.5.1", "0.5.0"), badUrl})), "an entry with a foreign url");
    Check(signedBad(Index(3, {bigEntry})), "an entry over 16 MiB");
    Check(signedBad(Index(3, {badHash})), "an entry with a bad sha256");
    Check(signedBad(Index(3, {Entry("0.5.1", "0.5.0"), Entry("0.5.1", "0.5.0")})), "a version listed twice");
    Check(signedBad(Index(0, {Entry("0.5.1", "0.5.0")})), "serial 0");
    Check(signedBad(Index(3, {})), "no modules");
    Check(signedBad("[1,2]"), "not an object");

    // Choice: latest compatible, pin, rejected, incompatible.
    if (parsed) {
        const QSet<QString> caps{"viewer.seek", "app.status"};
        const auto pick = [&](const QString &app, const QString &pin, QSet<QString> rejected = {}, QSet<QString> c = {}) {
            const auto *e = ChooseVoiceModule(*parsed, pin, app, 1, c.isEmpty() ? caps : c, rejected);
            return e ? e->version : QString();
        };
        Check(pick("0.5.1", {}) == "0.5.2", "latest compatible");
        Check(pick("0.5.0", {}) == "0.5.1", "0.5.2 needs app 0.5.1");
        Check(pick("0.5.1", "0.5.1") == "0.5.1", "pinned (rollback)");
        Check(pick("0.5.1", "9.9.9") == "0.5.2", "a pin that is not listed: latest compatible");
        Check(pick("0.5.1", {}, {QString(64, QLatin1Char('a'))}) == QString(), "every rejected: none");
        Check(pick("0.5.1", {}, {}, {"app.status"}) == "0.5.1", "a missing required capability skips the version");
        const auto why = CheckVoiceCompatibility(parsed->modules[0], "0.5.0", 1, caps);
        Check(!why.compatible && why.reason == "Needs ForeverTAS 0.5.1 or later", "greyed reason: " + why.reason);
        Check(!CheckVoiceCompatibility(parsed->modules[1], "0.5.1", 2, caps).compatible, "another interface");
        // The reason names what is really needed (cc-fvw F2: an interface mismatch is not "needs 0.5.0").
        auto newer = parsed->modules[2];
        newer.interfaceVersion = 2;
        const auto needsNewer = CheckVoiceCompatibility(newer, "0.5.0", 1, caps);
        Check(!needsNewer.compatible && needsNewer.reason == "Needs a newer ForeverTAS (voice interface 2; this one has 1)",
              "newer interface reason: " + needsNewer.reason);
        const auto older = CheckVoiceCompatibility(parsed->modules[2], "0.5.0", 2, caps);
        Check(!older.compatible && older.reason == "Made for an older ForeverTAS (voice interface 1; this one has 2)",
              "older interface reason: " + older.reason);
    }

    std::cout << "voice index " << (failures ? "FAILED" : "passed") << "\n";
    return failures ? 1 : 0;
}
