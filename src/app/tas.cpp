#include "app/tas.h"

#include "app/autorestart_options.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>

namespace forevertas::app {
namespace {

QString NowUtc() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

}  // namespace

Tas::Tas(QString id, QObject *parent) : QObject(parent), id_(std::move(id)), createdUtc_(NowUtc()) {}

QString Tas::baseScript() const {
    if (baseScript_) return *baseScript_;
    QFile f(baseFile_);
    if (!f.open(QIODevice::ReadOnly)) return {};
    auto bytes = f.readAll();
    if (f.error() != QFileDevice::NoError) return {};
    auto script = QString::fromUtf8(bytes);
    if (readers_) baseScript_ = script;
    return script;
}

QString Tas::comparisonBaseStamp() const {
    constexpr qint64 limit=262144;
    const auto revision=QStringLiteral("%1:%2").arg(baseRevision_).arg(editSerial_);
    if(baseScript_) return !baseScript_->isEmpty() && baseScript_->size()<=limit ? revision+QStringLiteral(":memory") : QString{};
    if(baseFile_.isEmpty()) return {};
    const QFileInfo f(baseFile_);
    if(f.isSymLink() || !f.isFile() || !f.isReadable() || f.size()<1 || f.size()>limit) return {};
    return revision+QStringLiteral(":file:%1:%2:%3").arg(f.size())
            .arg(f.lastModified().toMSecsSinceEpoch()).arg(f.metadataChangeTime().toMSecsSinceEpoch());
}

QString Tas::boundedComparisonBase(const QString &stamp) const {
    if(stamp.isEmpty() || stamp!=comparisonBaseStamp()) return {};
    if(baseScript_) return *baseScript_;
    QFile f(baseFile_);
    if(!f.open(QIODevice::ReadOnly))return {};
    const auto bytes=f.read(262145); // never readAll on a mutable backing file
    if(bytes.isEmpty() || bytes.size()>262144 || !f.atEnd() || f.error()!=QFileDevice::NoError ||
       comparisonBaseStamp()!=stamp)return {};
    const auto script=QString::fromUtf8(bytes);
    return script.toUtf8()==bytes ? script : QString{}; // reject malformed or lossy bytes
}

bool Tas::readDetails() const {
    if (detailsReady_) return true;
    QFile file(recordFile_);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject() || doc.object().value(QStringLiteral("id")).toString() != id_) return false;
    lineage_ = doc.object().value(QStringLiteral("lineage")).toVariant().toList();
    defaultSetup_ = doc.object().value(QStringLiteral("defaultSetup")).toVariant().toMap();
    detailsReady_ = true;
    return true;
}

QVariantList Tas::lineage() const {
    if (!readDetails()) return {};
    auto result = lineage_; releaseCleanDetails(); return result;
}
QVariantMap Tas::defaultSetup() const {
    if (!readDetails()) return {};
    auto result = defaultSetup_; releaseCleanDetails(); return result;
}

void Tas::restoreIndex(const QVariantMap &info, int count, const QString &recordFile, const QString &baseFile) {
    restore(info, {});
    recordFile_ = recordFile; baseFile_ = baseFile;
    baseScript_.reset(); lineageCount_ = count; detailsReady_ = false;
}

void Tas::releaseCleanDetails() const {
    if (readers_ || recordFile_.isEmpty() || editSerial_ != committedSerial_) return;
    if (detailsReady_) lineageCount_ = int(lineage_.size());
    lineage_.clear(); defaultSetup_.clear(); detailsReady_ = false;
}

void Tas::releaseCleanPayload() {
    if (readers_ || recordFile_.isEmpty() || editSerial_ != committedSerial_) return;
    releaseCleanDetails(); baseScript_.reset();
}

void Tas::pinPayload() {
    if (++readers_ != 1) return;
    if (!readDetails()) {
        emit payloadReadFailed(tr("Could not read the saved details for %1. Check your results folder.").arg(name_));
        return;
    }
    static_cast<void>(baseScript());
    if (!baseScript_)
        emit payloadReadFailed(tr("Could not read the saved Base for %1. Check your results folder.").arg(name_));
}

void Tas::unpinPayload() {
    Q_ASSERT(readers_ > 0);
    if (--readers_ == 0) releaseCleanPayload();
}

void Tas::markCommitted(quint64 serial, const QString &recordFile, const QString &baseFile) {
    if (serial != editSerial_) return;
    committedSerial_ = serial;
    recordFile_ = recordFile; baseFile_ = baseFile;
    releaseCleanPayload();
}

std::shared_ptr<TasBaseFeed> Tas::feed() const {
    if (auto held = feed_.lock()) return held;
    auto created = std::make_shared<TasBaseFeed>();
    created->publish({baseRevision_, baseScript()});
    feed_ = created;
    return created;
}

QString Tas::NewId() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

void Tas::setName(const QString &value) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty() || trimmed == name_) return;
    name_ = trimmed;
    ++editSerial_;
    emit nameChanged();
    emit changed();
}

void Tas::setMap(const QString &scenarioPath, const QString &mapKey, const QString &rawMapName) {
    // shown as the game shows it, without its formatting codes
    const QString mapName = PlainMapName(rawMapName);
    if (scenarioPath_ == scenarioPath && mapKey_ == mapKey && mapName_ == mapName) return;
    scenarioPath_ = scenarioPath;
    mapKey_ = mapKey;
    mapName_ = mapName;
    ++editSerial_;
    emit mapChanged();
    emit changed();
}

void Tas::setValidationSeed(std::optional<std::uint32_t> seed) {
    if (validationSeed_ == seed) return;
    validationSeed_ = seed;
    ++editSerial_;
    emit mapChanged();
    emit changed();
}

void Tas::setStored(bool value) {
    if (stored_ == value) return;
    stored_ = value;
    emit storedChanged();
}

void Tas::setDefaultSetup(const QVariantMap &setup) {
    if (!readDetails()) {
        emit payloadReadFailed(tr("Could not read the saved setup for %1. It has not been overwritten.").arg(name_));
        return;
    }
    if (defaultSetup_ == setup) return;
    defaultSetup_ = setup;
    ++editSerial_;
    emit defaultSetupChanged();
    emit changed();
}

void Tas::initialize(const QString &name, const QVariantMap &origin) {
    name_ = name.trimmed().isEmpty() ? QStringLiteral("TAS") : name.trimmed();
    origin_ = origin;
}

void Tas::setBase(const QString &script, const BaseChange &change) {
    if (!readDetails()) {
        emit payloadReadFailed(tr("Could not read the saved history for %1. The Base has not been overwritten.").arg(name_));
        return;
    }
    if (script == baseScript() && !lineage_.isEmpty()) return;
    const bool coalesce = change.kind == QLatin1String("edit") && !lineage_.isEmpty() &&
            lineage_.last().toMap().value(QStringLiteral("kind")).toString() == QLatin1String("edit") &&
            lineage_.last().toMap().value(QStringLiteral("tabId")).toString() == change.tabId &&
            searchedRevision_ != baseRevision_;
    if (coalesce) unwritten_.remove(lineage_.takeLast().toMap().value(QStringLiteral("revision")).toInt());
    baseScript_ = script;
    ++baseRevision_;
    unwritten_.insert(baseRevision_, script);
    QVariantMap entry{{QStringLiteral("revision"), baseRevision_},
                      {QStringLiteral("kind"), change.kind.isEmpty() ? QStringLiteral("edit") : change.kind},
                      {QStringLiteral("utc"), NowUtc()}};
    if (!change.tabId.isEmpty()) entry.insert(QStringLiteral("tabId"), change.tabId);
    if (!change.tabName.isEmpty()) entry.insert(QStringLiteral("tabName"), change.tabName);
    if (!change.source.isEmpty()) entry.insert(QStringLiteral("source"), change.source);
    if (!change.note.isEmpty()) entry.insert(QStringLiteral("note"), change.note);
    lineage_.append(entry);
    if (auto held = feed_.lock()) held->publish({baseRevision_, script});
    ++editSerial_;
    emit baseChanged(baseRevision_, change.tabId);
    emit changed();
}

bool Tas::unwrittenBase(int revision, QString *script) const {
    const auto found = unwritten_.constFind(revision);
    if (found == unwritten_.constEnd()) return false;
    if (script != nullptr) *script = found.value();
    return true;
}

void Tas::noteSearched(int revision) {
    if (searchedRevision_ == revision) return;
    searchedRevision_ = revision;
    ++editSerial_;
    emit changed();
}

QVariantMap Tas::record() const {
    if (!readDetails()) return {};
    return {{QStringLiteral("id"), id_},
            {QStringLiteral("name"), name_},
            {QStringLiteral("mapKey"), mapKey_},
            {QStringLiteral("mapName"), mapName_},
            {QStringLiteral("scenarioPath"), scenarioPath_},
            {QStringLiteral("baseRevision"), baseRevision_},
            {QStringLiteral("searchedRevision"), searchedRevision_},
            {QStringLiteral("lineage"), lineage_},
            {QStringLiteral("origin"), origin_},
            {QStringLiteral("createdUtc"), createdUtc_},
            {QStringLiteral("defaultSetup"), defaultSetup_},
            {QStringLiteral("validationSeed"), validationSeedValue()}};
}

void Tas::restore(const QVariantMap &record, const QString &baseScript) {
    name_ = record.value(QStringLiteral("name")).toString();
    mapKey_ = record.value(QStringLiteral("mapKey")).toString();
    mapName_ = record.value(QStringLiteral("mapName")).toString();
    scenarioPath_ = record.value(QStringLiteral("scenarioPath")).toString();
    baseRevision_ = record.value(QStringLiteral("baseRevision")).toInt();
    searchedRevision_ = record.value(QStringLiteral("searchedRevision"), -1).toInt();
    lineage_ = record.value(QStringLiteral("lineage")).toList();
    origin_ = record.value(QStringLiteral("origin")).toMap();
    createdUtc_ = record.value(QStringLiteral("createdUtc"), createdUtc_).toString();
    defaultSetup_ = record.value(QStringLiteral("defaultSetup")).toMap();
    const qint64 seed = record.value(QStringLiteral("validationSeed"), -1).toLongLong();
    validationSeed_ = seed >= 0 ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(seed)) : std::nullopt;
    detailsReady_ = true;
    baseScript_ = baseScript;
    if (auto held = feed_.lock()) held->publish({baseRevision_, baseScript});
}

}  // namespace forevertas::app
