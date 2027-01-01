#ifndef FOREVERTAS_APP_TAS_H
#define FOREVERTAS_APP_TAS_H

#include <QMap>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace forevertas::app {

// A TAS's base as a running search reads it: its revision and inputs.
// Searches read it from their own thread at each restart (docs/TABS.md).
class TasBaseFeed {
public:
    struct Base {
        int revision = 0;
        QString script;
    };
    Base current() const {
        const std::lock_guard<std::mutex> hold(lock_);
        return base_;
    }
    void publish(Base base) {
        const std::lock_guard<std::mutex> hold(lock_);
        base_ = std::move(base);
    }

private:
    mutable std::mutex lock_;
    Base base_;
};

// A TAS (docs/TABS.md): a named strategy on a map. Its run is its base
// inputs, each change of them a revision in its lineage (where it came
// from: a replay, a kept result, an edit, a branch); its default setup is
// what a new tab on it starts from. Tabs show a TAS; tabs on the same TAS
// share its base. A TAS without a map yet (a new tab's) is not saved
// (stored() false) until a map is opened in its tab.
class Tas final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString id READ id CONSTANT)
    Q_PROPERTY(QString name READ name WRITE setName NOTIFY nameChanged)
    Q_PROPERTY(QString mapKey READ mapKey NOTIFY mapChanged)
    Q_PROPERTY(QString mapName READ mapName NOTIFY mapChanged)
    // The replay or challenge file the map loads from.
    Q_PROPERTY(QString scenarioPath READ scenarioPath NOTIFY mapChanged)
    Q_PROPERTY(QString baseScript READ baseScript NOTIFY baseChanged)
    Q_PROPERTY(int baseRevision READ baseRevision NOTIFY baseChanged)
    // [{revision, kind, utc, tabId, tabName, source, note}], oldest first;
    // kind: "start", "replay", "code" (a run code), "keep", "edit",
    // "branch", "history".
    Q_PROPERTY(QVariantList lineage READ lineage NOTIFY baseChanged)
    // Where it was branched from: {tasId, tasName, revision, atMs} or, from
    // a History row, {session, restart, tasId}; empty for a TAS of its own.
    Q_PROPERTY(QVariantMap origin READ origin CONSTANT)
    Q_PROPERTY(QString createdUtc READ createdUtc CONSTANT)
    Q_PROPERTY(bool stored READ stored NOTIFY storedChanged)
    // The validation seed of a map rebuilt from a run code (the spawn
    // depends on it); -1 when the map file has its own (a replay).
    Q_PROPERTY(qint64 validationSeed READ validationSeedValue NOTIFY mapChanged)

public:
    // How the base came to change, for its lineage.
    struct BaseChange {
        QString kind;
        QString tabId;
        QString tabName;
        // a History row, a search, an attempt: where the inputs come from
        QVariantMap source;
        QString note;
    };

    explicit Tas(QString id, QObject *parent = nullptr);
    // A new id (a UUID without braces).
    static QString NewId();

    QString id() const { return id_; }
    QString name() const { return name_; }
    void setName(const QString &value);
    QString mapKey() const { return mapKey_; }
    QString mapName() const { return mapName_; }
    QString scenarioPath() const { return scenarioPath_; }
    // A new TAS's map (or a scratch TAS's, before it is saved); an existing
    // TAS keeps its map.
    void setMap(const QString &scenarioPath, const QString &mapKey, const QString &mapName);
    QString baseScript() const;
    const std::optional<QString> &residentBase() const { return baseScript_; }
    // Voice candidates contain only this native revision/stamp, never a
    // file name or script. Read the one chosen payload only, with a hard cap.
    QString comparisonBaseStamp() const;
    QString boundedComparisonBase(const QString &expectedStamp) const;
    void pinPayload();
    void unpinPayload();
    quint64 editSerial() const { return editSerial_; }
    void markCommitted(quint64 serial, const QString &recordFile, const QString &baseFile);
    // Keep only display/index fields when listing an unopened disk entry.
    void restoreIndex(const QVariantMap &index, int lineageCount, const QString &recordFile, const QString &baseFile);
    int baseRevision() const { return baseRevision_; }
    QVariantList lineage() const;
    int lineageCount() const { return detailsReady_ ? int(lineage_.size()) : lineageCount_; }
    QVariantMap origin() const { return origin_; }
    std::optional<std::uint32_t> validationSeed() const { return validationSeed_; }
    qint64 validationSeedValue() const { return validationSeed_ ? static_cast<qint64>(*validationSeed_) : -1; }
    void setValidationSeed(std::optional<std::uint32_t> seed);
    QString createdUtc() const { return createdUtc_; }
    bool stored() const { return stored_; }
    void setStored(bool value);
    QVariantMap defaultSetup() const;
    void setDefaultSetup(const QVariantMap &setup);

    // The base becomes script: a new revision. An edit right after an edit
    // from the same tab (nothing searched from it yet) replaces it.
    void setBase(const QString &script, const BaseChange &change);
    // A search started from this revision (an edit after it is kept apart).
    void noteSearched(int revision);
    // The base revisions made since they were last taken (TasLibrary writes
    // each one's file), by revision; an edit replaced by the next one is not
    // among them. unwrittenBase: one of them ("" and false when it is not).
    QMap<int, QString> takeUnwrittenBases() { return std::exchange(unwritten_, {}); }
    bool unwrittenBase(int revision, QString *script) const;
    std::shared_ptr<TasBaseFeed> feed() const;

    // Saved form (TasLibrary): everything but the base revisions' inputs,
    // which are files of their own.
    QVariantMap record() const;
    // From a record and the base's inputs (TasLibrary).
    void restore(const QVariantMap &record, const QString &baseScript);
    // A new TAS's own beginnings.
    void initialize(const QString &name, const QVariantMap &origin);

signals:
    void payloadReadFailed(const QString &reason);
    void nameChanged();
    void mapChanged();
    // revision: the new one; tabId: the tab that changed it.
    void baseChanged(int revision, const QString &tabId);
    void storedChanged();
    void defaultSetupChanged();
    // Anything saved changed.
    void changed();

private:
    QString id_;
    QString name_;
    QString mapKey_;
    QString mapName_;
    QString scenarioPath_;
    mutable std::optional<QString> baseScript_{QString{}};
    QString recordFile_, baseFile_;
    mutable bool detailsReady_ = true;
    int readers_ = 0;
    mutable int lineageCount_ = 0;
    quint64 editSerial_ = 0, committedSerial_ = 0;
    bool readDetails() const;
    void releaseCleanPayload();
    void releaseCleanDetails() const;
    int baseRevision_ = 0;
    mutable QVariantList lineage_;
    QVariantMap origin_;
    std::optional<std::uint32_t> validationSeed_;
    QString createdUtc_;
    mutable QVariantMap defaultSetup_;
    bool stored_ = false;
    int searchedRevision_ = -1;
    QMap<int, QString> unwritten_;
    mutable std::weak_ptr<TasBaseFeed> feed_;
};

}  // namespace forevertas::app

#endif
