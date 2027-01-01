#pragma once
// The voice module index (docs/VOICE_MODULES.md): the list of voice module
// versions, published with ForeverTAS-Voice's releases and signed with
// Ed25519. The app trusts an entry only from an index whose signature checks
// against the key built into the app, and a module file only when its SHA-256
// is the entry's.
#include <QByteArray>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include <optional>

namespace forevertas::app {

inline constexpr qint64 kVoiceModuleMaxSize = 16 << 20;

struct VoiceModuleEntry {
    QString version;
    int interfaceVersion = 0;
    QStringList requires_;
    QStringList optional;
    QString minApp;
    QString sha256;
    qint64 size = 0;
    QString url;
    QString changelog;
    QString builtFrom;
    int selftestCases = 0;
};

// A module file to load, with the SHA-256 (hex) its bytes must have.
struct VoiceModuleFile {
    QString path;
    QString sha256;
};

struct VoiceIndex {
    qint64 serial = 0;
    QList<VoiceModuleEntry> modules;  // newest version first
};

// -1, 0, 1 by semantic version (a pre-release sorts before its release).
int CompareVoiceVersions(const QString &a, const QString &b);
bool VoiceModuleUrlAllowed(const QString &url);

// The index's bytes, its .sig file (base64 of 64 bytes) and the 32-byte
// public key. nullopt with a problem when the signature, the JSON or any
// entry is wrong: one bad entry rejects the whole index.
std::optional<VoiceIndex> ParseSignedVoiceIndex(const QByteArray &index, const QByteArray &signature,
                                                const QByteArray &publicKey, QString *problem);

// The key built into this app (FOREVERTAS_VOICE_INDEX_KEY, base64); empty in
// builds without one, which then use only their bundled module.
QByteArray VoiceIndexPublicKey();

struct VoiceCompatibility {
    bool compatible = false;
    QString reason;  // why not, for the picker ("Needs ForeverTAS 0.5.2 or later")
};
VoiceCompatibility CheckVoiceCompatibility(const VoiceModuleEntry &entry, const QString &appVersion, int interfaceVersion,
                                           const QSet<QString> &capabilities);

// The module to use: the pinned version when it is listed and compatible,
// else the newest compatible one ("Latest compatible") that is not in
// `rejected` (SHA-256s that failed to load or their self-test here).
const VoiceModuleEntry *ChooseVoiceModule(const VoiceIndex &index, const QString &pinned, const QString &appVersion,
                                          int interfaceVersion, const QSet<QString> &capabilities,
                                          const QSet<QString> &rejected);

}  // namespace forevertas::app
