#pragma once

#include <QCache>
#include <QDir>
#include <QFileInfo>
#include <QString>

#include <cstdint>
#include <mutex>

namespace forevertas::viewer {

// A deliberate reload is a new document generation, even for an in-place save
// that preserved the same length and timestamps. Do no content I/O on the UI
// thread. Eviction cannot revive an earlier generation (IDs are never reused).
inline std::uint64_t ScenarioEpoch(const QString &path, bool refresh = false) {
    auto key = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    static std::mutex mutex;
    static QCache<QString, std::uint64_t> seen(1024);
    static std::uint64_t next = 0;
    const std::lock_guard lock(mutex);
    if (!refresh) {
        if (const auto *id = seen.object(key)) return *id;
    }
    const auto id = ++next;
    seen.insert(key, new std::uint64_t(id));
    return id;
}

inline QString SharedScenarioKey(const QString &packs, const QString &path,
                                 const QString &seed, std::uint64_t epoch) {
    return packs + QLatin1Char('\n') + path + QLatin1Char('\n') + seed +
           QLatin1Char('\n') + QString::number(static_cast<qulonglong>(epoch));
}

} // namespace forevertas::viewer
