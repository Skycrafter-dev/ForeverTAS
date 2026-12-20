#ifndef FOREVERTAS_APP_LOCAL_RESULT_EXPORT_H
#define FOREVERTAS_APP_LOCAL_RESULT_EXPORT_H

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <optional>

namespace forevertas::app {

// The spoken argument is a short label, never a path. A plan captures the
// canonical destination and the exact bytes reviewed, not a mutable run.
struct LocalResultExport {
    QString path;
    QByteArray sha256;
    qint64 size = 0;
    QDateTime born, modified, metadataChanged;

    QString name() const;
    QString reviewKey() const;
    bool existsUnchanged(const QString &folder) const;
    bool publish(const QByteArray &inputs);
    bool moveToTrash(const QString &folder) const;
};

std::optional<LocalResultExport> PrepareLocalResultExport(
        const QString &folder, const QString &label, const QByteArray &inputs);
}  // namespace forevertas::app

#endif
