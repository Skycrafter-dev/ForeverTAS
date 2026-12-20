#include "app/voice_index.h"

#include "monocypher-ed25519.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>

#ifndef FOREVERTAS_VOICE_INDEX_KEY
#define FOREVERTAS_VOICE_INDEX_KEY ""
#endif

namespace forevertas::app {
namespace {

const QRegularExpression &VersionPattern() {
    static const QRegularExpression pattern(QStringLiteral("^([0-9]+)\\.([0-9]+)\\.([0-9]+)(?:-([0-9A-Za-z.]+))?$"));
    return pattern;
}

bool StringList(const QJsonValue &value, QStringList *out) {
    if (value.isUndefined()) return true;
    if (!value.isArray()) return false;
    for (const auto &item : value.toArray()) {
        if (!item.isString()) return false;
        out->append(item.toString());
    }
    return true;
}

// Pre-release identifiers: numeric ones compare as numbers and sort first.
int ComparePrerelease(const QString &a, const QString &b) {
    if (a == b) return 0;
    if (a.isEmpty()) return 1;
    if (b.isEmpty()) return -1;
    const auto x = a.split(u'.'), y = b.split(u'.');
    for (qsizetype i = 0; i < std::min(x.size(), y.size()); ++i) {
        bool xn = false, yn = false;
        const auto xv = x[i].toLongLong(&xn), yv = y[i].toLongLong(&yn);
        if (xn && yn) {
            if (xv != yv) return xv < yv ? -1 : 1;
        } else if (xn != yn) {
            return xn ? -1 : 1;
        } else if (const int c = x[i].compare(y[i]); c != 0) {
            return c < 0 ? -1 : 1;
        }
    }
    return x.size() == y.size() ? 0 : (x.size() < y.size() ? -1 : 1);
}

}  // namespace

int CompareVoiceVersions(const QString &a, const QString &b) {
    const auto x = VersionPattern().match(a), y = VersionPattern().match(b);
    if (!x.hasMatch() || !y.hasMatch()) return a.compare(b) < 0 ? -1 : (a == b ? 0 : 1);
    for (int i = 1; i <= 3; ++i) {
        const auto xv = x.captured(i).toLongLong(), yv = y.captured(i).toLongLong();
        if (xv != yv) return xv < yv ? -1 : 1;
    }
    return ComparePrerelease(x.captured(4), y.captured(4));
}

bool VoiceModuleUrlAllowed(const QString &text) {
    const QUrl url(text, QUrl::StrictMode);
    static const QRegularExpression path(
            QStringLiteral("^/Skycrafter-dev/ForeverTAS-Voice/releases/download/[A-Za-z0-9._-]+/[A-Za-z0-9._-]+\\.wasm$"));
    return url.isValid() && url.scheme() == QLatin1String("https") && url.host() == QLatin1String("github.com") &&
           url.port() == -1 && url.userInfo().isEmpty() && !url.hasQuery() && !url.hasFragment() &&
           path.match(url.path()).hasMatch();
}

std::optional<VoiceIndex> ParseSignedVoiceIndex(const QByteArray &index, const QByteArray &signature,
                                                const QByteArray &publicKey, QString *problem) {
    const auto fail = [&](const QString &why) -> std::optional<VoiceIndex> {
        if (problem) *problem = why;
        return std::nullopt;
    };
    if (publicKey.size() != 32) return fail(QStringLiteral("this build has no voice index key"));
    const auto sig = QByteArray::fromBase64(signature.trimmed(), QByteArray::AbortOnBase64DecodingErrors);
    if (sig.size() != 64) return fail(QStringLiteral("the index signature is not 64 bytes of base64"));
    if (crypto_ed25519_check(reinterpret_cast<const uint8_t *>(sig.constData()),
                             reinterpret_cast<const uint8_t *>(publicKey.constData()),
                             reinterpret_cast<const uint8_t *>(index.constData()), static_cast<size_t>(index.size())) != 0)
        return fail(QStringLiteral("the index signature does not match"));

    QJsonParseError error{};
    const auto doc = QJsonDocument::fromJson(index, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) return fail(QStringLiteral("the index is not a JSON object"));
    const auto root = doc.object();
    if (root.value(QStringLiteral("schema")).toString() != QLatin1String("forevertas.voice-index/1"))
        return fail(QStringLiteral("unknown index schema"));
    const auto serial = root.value(QStringLiteral("serial"));
    if (!serial.isDouble() || serial.toDouble() < 1 || serial.toDouble() != static_cast<double>(serial.toInteger()))
        return fail(QStringLiteral("the index serial is not a positive integer"));
    VoiceIndex out;
    out.serial = serial.toInteger();
    const auto modules = root.value(QStringLiteral("modules")).toArray();
    if (modules.isEmpty()) return fail(QStringLiteral("the index lists no module"));
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{64}$"));
    QSet<QString> versions;
    for (const auto &value : modules) {
        const auto m = value.toObject();
        VoiceModuleEntry e;
        e.version = m.value(QStringLiteral("version")).toString();
        if (!VersionPattern().match(e.version).hasMatch()) return fail(QStringLiteral("a module has no valid version"));
        if (versions.contains(e.version)) return fail(e.version + QStringLiteral(" is listed twice"));
        versions.insert(e.version);
        const auto bad = [&](const char *field) { return fail(e.version + QStringLiteral(": bad ") + QLatin1String(field)); };
        if (!m.value(QStringLiteral("interface")).isDouble()) return bad("interface");
        e.interfaceVersion = m.value(QStringLiteral("interface")).toInt();
        e.sha256 = m.value(QStringLiteral("sha256")).toString();
        if (!hex.match(e.sha256).hasMatch()) return bad("sha256");
        e.size = m.value(QStringLiteral("size")).toInteger();
        if (e.size <= 0 || e.size > kVoiceModuleMaxSize) return bad("size");
        e.url = m.value(QStringLiteral("url")).toString();
        if (!VoiceModuleUrlAllowed(e.url)) return bad("url");
        e.minApp = m.value(QStringLiteral("min_app")).toString();
        if (!VersionPattern().match(e.minApp).hasMatch()) return bad("min_app");
        if (!StringList(m.value(QStringLiteral("requires")), &e.requires_)) return bad("requires");
        if (!StringList(m.value(QStringLiteral("optional")), &e.optional)) return bad("optional");
        const auto changelog = m.value(QStringLiteral("changelog"));
        if (!changelog.isUndefined() && !changelog.isString()) return bad("changelog");
        e.changelog = changelog.toString();
        e.builtFrom = m.value(QStringLiteral("built_from")).toString();
        e.selftestCases = m.value(QStringLiteral("selftest")).toObject().value(QStringLiteral("cases")).toInt();
        out.modules.append(e);
    }
    std::sort(out.modules.begin(), out.modules.end(), [](const VoiceModuleEntry &a, const VoiceModuleEntry &b) {
        return CompareVoiceVersions(a.version, b.version) > 0;
    });
    return out;
}

QByteArray VoiceIndexPublicKey() {
    static const QByteArray key = [] {
        const auto decoded = QByteArray::fromBase64(QByteArrayLiteral(FOREVERTAS_VOICE_INDEX_KEY),
                                                    QByteArray::AbortOnBase64DecodingErrors);
        return decoded.size() == 32 ? decoded : QByteArray();
    }();
    return key;
}

VoiceCompatibility CheckVoiceCompatibility(const VoiceModuleEntry &entry, const QString &appVersion, int interfaceVersion,
                                           const QSet<QString> &capabilities) {
    if (entry.interfaceVersion > interfaceVersion)
        return {false, CompareVoiceVersions(appVersion, entry.minApp) < 0
                               ? QStringLiteral("Needs ForeverTAS %1 or later").arg(entry.minApp)
                               : QStringLiteral("Needs a newer ForeverTAS (voice interface %1; this one has %2)")
                                         .arg(entry.interfaceVersion).arg(interfaceVersion)};
    if (entry.interfaceVersion < interfaceVersion)
        return {false, QStringLiteral("Made for an older ForeverTAS (voice interface %1; this one has %2)")
                               .arg(entry.interfaceVersion).arg(interfaceVersion)};
    if (CompareVoiceVersions(appVersion, entry.minApp) < 0)
        return {false, QStringLiteral("Needs ForeverTAS %1 or later").arg(entry.minApp)};
    for (const auto &name : entry.requires_)
        if (!capabilities.contains(name)) return {false, QStringLiteral("Not for this ForeverTAS (it has no %1)").arg(name)};
    return {true, {}};
}

const VoiceModuleEntry *ChooseVoiceModule(const VoiceIndex &index, const QString &pinned, const QString &appVersion,
                                          int interfaceVersion, const QSet<QString> &capabilities,
                                          const QSet<QString> &rejected) {
    const auto usable = [&](const VoiceModuleEntry &e) {
        return !rejected.contains(e.sha256) && CheckVoiceCompatibility(e, appVersion, interfaceVersion, capabilities).compatible;
    };
    if (!pinned.isEmpty())
        for (const auto &e : index.modules)
            if (e.version == pinned && usable(e)) return &e;
    for (const auto &e : index.modules)
        if (usable(e)) return &e;
    return nullptr;
}

}  // namespace forevertas::app
