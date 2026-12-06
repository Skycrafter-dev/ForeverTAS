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

#include <optional>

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
    // A TAS of a tab with no map yet, now on a map: saved from now on.
    void adopt(Tas *tas);
    // Gone for good, with its saved files (the caller closed its tabs).
    bool remove(const QString &id);
    // The base's inputs at a revision of its lineage ("" when unknown).
    QString baseAt(const Tas *tas, int revision) const;
    // A name not used yet by the map's TASes ("name", "name 2"...).
    QString freeName(const QString &mapKey, const QString &name);

    // Everything waiting to be written, now (closing).
    void flush();
    // The folder of a TAS's files.
    QString directory(const Tas *tas) const;

signals:
    void tasAdded(forevertas::app::Tas *tas);
    void tasRemoved(const QString &id, const QString &mapKey);
    // A TAS's name, base or default setup changed.
    void tasChanged(forevertas::app::Tas *tas);

private:
    void watch(Tas *tas);
    void scheduleSave(Tas *tas);
    void save(Tas *tas);
    // Its base revisions not written yet, each to its file (at once: the
    // lineage names them, and they are read back from there).
    void writeBases(Tas *tas);
    void resetToNewRoot();

    QHash<QString, Tas *> tases_;
    // where each TAS's files were last read or written (another results
    // folder: its older revisions are copied from there)
    QHash<QString, QString> folders_;
    QSet<QString> loadedMaps_;
    QSet<QString> pending_;
    // What the writer's thread has still to put on the disk: base revisions (id + '/' + revision -> script) and
    // deleted TASes, so reading them never waits for the disk
    QHash<QString, QString> writing_;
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
