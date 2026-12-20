#include "app/local_result_export.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryFile>

namespace forevertas::app {
namespace {
constexpr auto kLimit = 1024 * 1024;

QString LocalFolder(const QString &folder) {
    // Use only an existing, deliberately chosen local directory. Do not
    // manufacture parents, follow a picker replacement or accept UNC.
    const auto path = QDir::fromNativeSeparators(folder);
    if (!QDir::isAbsolutePath(path) || path.startsWith(QLatin1String("//")) ||
        path.startsWith(QLatin1Char(':')) || path.contains(QChar::Null)) return {};
    const QFileInfo dir(path);
    if (!dir.isDir() || dir.isSymLink() || !dir.isWritable()) return {};
#ifdef Q_OS_WIN
    if (dir.isJunction()) return {};
    constexpr auto compare = Qt::CaseInsensitive;
#else
    constexpr auto compare = Qt::CaseSensitive;
#endif
    const auto actual = dir.canonicalFilePath();
    if (actual.isEmpty() || actual.compare(QDir::cleanPath(path), compare) != 0) return {};
    return actual;
}

bool Vacant(const QString &path) {
    const QFileInfo target(path);
    return !target.exists() && !target.isSymLink();
}

QByteArray Hash(const QByteArray &data) {
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}
}  // namespace

std::optional<LocalResultExport> PrepareLocalResultExport(
        const QString &folder, const QString &label, const QByteArray &inputs) {
    if (inputs.trimmed().isEmpty() || inputs.size() > kLimit) return {};
    static const QRegularExpression safe(QStringLiteral(R"(\A[a-z0-9]+(?: [a-z0-9]+){0,4}\z)"));
    if (!label.isEmpty() && (label.size() > 32 || !safe.match(label).hasMatch())) return {};
    const auto dir = LocalFolder(folder);
    if (dir.isEmpty()) return {};
    LocalResultExport plan;
    plan.sha256 = Hash(inputs);
    plan.size = inputs.size();
    auto slug = label.isEmpty() ? QString::fromLatin1(plan.sha256.toHex().left(10)) : label;
    slug.replace(u' ', u'-');
    plan.path = QDir(dir).filePath(QStringLiteral("forevertas-best-%1.txt").arg(slug));
    if (!Vacant(plan.path)) return {};
    return plan;
}

QString LocalResultExport::name() const {
    return QFileInfo(path).fileName();
}

QString LocalResultExport::reviewKey() const {
    return path + QChar(0x1e) + QString::fromLatin1(sha256.toHex());
}

bool LocalResultExport::publish(const QByteArray &inputs) {
    const auto dir = QFileInfo(path).path();
    if (dir.isEmpty() || dir != LocalFolder(dir) || !Vacant(path) ||
        size <= 0 || size > kLimit || inputs.size() != size || Hash(inputs) != sha256) return false;
    // Write off to the side. QTemporaryFile::rename never overwrites an
    // existing result; unlike QSaveFile this is create-only on commit too.
    QTemporaryFile staged(QDir(dir).filePath(QStringLiteral(".forevertas-export-XXXXXX")));
    if (!staged.open() || staged.write(inputs) != inputs.size() || !staged.flush()) return false;
    staged.close();
    if (staged.error() != QFileDevice::NoError || !Vacant(path) || !staged.rename(path)) return false;
    staged.setAutoRemove(false);
    const QFileInfo saved(path);
    born = saved.birthTime();
    modified = saved.lastModified();
    metadataChanged = saved.metadataChangeTime();
    return true;
}

bool LocalResultExport::existsUnchanged(const QString &folder) const {
    const auto dir = LocalFolder(folder);
    const QFileInfo saved(path);
    if (dir.isEmpty() || saved.path() != dir || saved.isSymLink() || !saved.isFile() ||
        saved.canonicalFilePath() != path || saved.size() != size || size <= 0 || size > kLimit ||
        !modified.isValid() || saved.birthTime() != born || saved.lastModified() != modified ||
        saved.metadataChangeTime() != metadataChanged) return false;
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly)) return false;
    const auto bytes = source.read(size + 1);
    return source.error() == QFileDevice::NoError && bytes.size() == size && Hash(bytes) == sha256;
}

bool LocalResultExport::moveToTrash(const QString &folder) const {
    // Never use remove() as a fallback. Only a separate, reviewed undo
    // of our own most recent, unchanged export can reach the system trash.
    return existsUnchanged(folder) && QFile::moveToTrash(path);
}
}  // namespace forevertas::app
