#ifndef FOREVERTAS_APP_TAS_LIBRARY_H
#define FOREVERTAS_APP_TAS_LIBRARY_H

#include "app/tas.h"

#include <QAbstractListModel>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantMap>

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

namespace forevertas::app {

// The inputs of script up to atMs (race time, ms): what a TAS branched at
// that moment starts from. A range that goes past it keeps its start.
QString CutInputScript(const QString &script, qint64 atMs);

// Every TAS, saved by map next to the map's results (docs/TABS.md):
// <results folder>/<map>/tases/<id>/tas.json and its base revisions
// base-000001.txt... A map's TASes are read the first time it is asked for.
class TasLibrary final : public QObject {
    Q_OBJECT

public:
    explicit TasLibrary(QObject *parent = nullptr);
    ~TasLibrary() override;

    // A TAS read or made this session (nullptr when unknown).
    Tas *find(const QString &id) const;
    // Already indexed native objects only. Voice never opens a directory by module-supplied path.
    QList<Tas *> knownTasesForComparison(const QString &mapKey) const;
    // A map's TASes, oldest first (read from disk once).
    QList<Tas *> tasesForMap(const QString &mapKey);
    // The TAS id of the map, read if needed (nullptr when it is not there).
    Tas *load(const QString &mapKey, const QString &id);

    struct NewTas {
        QString mapKey;
        QString mapName;
        QString scenarioPath;
        QString name;
        QString baseScript;
        // the base's first lineage entry: "start", "replay", "branch",
        // "history"
        QString kind = QStringLiteral("start");
        QVariantMap source;
        QVariantMap origin;
        QVariantMap defaultSetup;
        std::optional<std::uint32_t> validationSeed;
        QString tabId;
        QString tabName;
    };
    Tas *create(const NewTas &values);
    // A TAS with the inputs of source up to atMs (its default setup too).
    Tas *branch(Tas *source, qint64 atMs, const QString &name);
    // A TAS from a History row: the inputs a restart of a session saved.
    // nullptr with *error when the row or its map cannot be read.
    Tas *fromHistory(const QString &sessionDirectory, qint64 restart, const QString &name,
                     QString *error = nullptr);
    // Read the native branch data without creating a TAS. An explicit cached
    // completed record enables the scoped voice preflight and bounded read.
    std::optional<NewTas> prepareHistoryCopy(const QString &sessionDirectory, qint64 restart,
            const QString &name, QString *error, const QVariantMap *expectedRecord = nullptr) const;
    // A TAS of a tab with no map yet, now on a map: saved from now on.
    void adopt(Tas *tas);
    // Gone for good, with its saved files (the caller closed its tabs). The
    // object itself goes once every one of `users` is destroyed: closed tabs
    // whose work on it is not over yet.
    bool remove(const QString &id, const std::vector<QObject *> &users = {});
    // The base's inputs at a revision of its lineage ("" when unknown).
    QString baseAt(const Tas *tas, int revision) const;
    // A name not used yet by the map's TASes ("name", "name 2"...).
    QString freeName(const QString &mapKey, const QString &name);

    // Everything waiting to be written, now (closing).
    void flush();
    // The folder of a TAS's files.
    QString directory(const Tas *tas) const;

signals:
    void saveFailed(const QString &reason);
    void tasAdded(forevertas::app::Tas *tas);
    void tasRemoved(const QString &id, const QString &mapKey);
    // A TAS's name, base or default setup changed.
    void tasChanged(forevertas::app::Tas *tas);

private:
    void watch(Tas *tas);
    void scheduleSave(Tas *tas);
    void queuePending();
    void save(Tas *tas);
    // Stage immutable Base revisions for one metadata-last autosave transaction.
    void writeBases(Tas *tas);
    void resetToNewRoot();

    // the results folder the TASes are saved in
    QString root_;
    QHash<QString, Tas *> tases_;
    // where each TAS's files were last read or written (another results
    // folder: its older revisions are copied from there)
    QHash<QString, QString> folders_;
    QSet<QString> loadedMaps_;
    QSet<QString> pending_;
    // Never discard these on a failed write: the same edit must be retryable without retyping.
    QHash<QString, QMap<int, QString>> writing_;
    QHash<QString, std::shared_ptr<std::atomic_bool>> latestSave_;
    QSet<QString> removed_;
    QTimer saveTimer_;
};

// A map's TASes for a list (the TASes panel): roles id, name, tas, baseRevision,
// createdUtc, origin, lineageCount.
class TasListModel final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString mapKey READ mapKey WRITE setMapKey NOTIFY mapKeyChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Role { IdRole = Qt::UserRole + 1, NameRole, TasRole, BaseRevisionRole, CreatedRole,
                OriginRole, LineageCountRole };
    explicit TasListModel(TasLibrary &library, QObject *parent = nullptr);

    QString mapKey() const { return mapKey_; }
    void setMapKey(const QString &mapKey);
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    Q_INVOKABLE forevertas::app::Tas *at(int row) const;

signals:
    void mapKeyChanged();
    void countChanged();

private:
    void reload();
    TasLibrary &library_;
    QString mapKey_;
    QList<QPointer<Tas>> rows_;
};

}  // namespace forevertas::app

#endif
