#include "app/tas.h"

#include "app/autorestart_options.h"

#include <QDateTime>
#include <QUuid>

namespace forevertas::app {
namespace {

QString NowUtc() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

}  // namespace

Tas::Tas(QString id, QObject *parent) : QObject(parent), id_(std::move(id)), createdUtc_(NowUtc()) {}

QString Tas::NewId() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

void Tas::setName(const QString &value) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty() || trimmed == name_) return;
    name_ = trimmed;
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
    emit mapChanged();
    emit changed();
}

void Tas::setValidationSeed(std::optional<std::uint32_t> seed) {
    if (validationSeed_ == seed) return;
    validationSeed_ = seed;
    emit mapChanged();
    emit changed();
}

void Tas::setStored(bool value) {
    if (stored_ == value) return;
    stored_ = value;
    emit storedChanged();
}

void Tas::setDefaultSetup(const QVariantMap &setup) {
    if (defaultSetup_ == setup) return;
    defaultSetup_ = setup;
    emit defaultSetupChanged();
    emit changed();
}

void Tas::initialize(const QString &name, const QVariantMap &origin) {
    name_ = name.trimmed().isEmpty() ? QStringLiteral("TAS") : name.trimmed();
    origin_ = origin;
}

void Tas::setBase(const QString &script, const BaseChange &change) {
    if (script == baseScript_ && !lineage_.isEmpty()) return;
    const bool coalesce = change.kind == QLatin1String("edit") && !lineage_.isEmpty() &&
            lineage_.last().toMap().value(QStringLiteral("kind")).toString() == QLatin1String("edit") &&
            lineage_.last().toMap().value(QStringLiteral("tabId")).toString() == change.tabId &&
            searchedRevision_ != baseRevision_;
    if (coalesce) unwritten_.remove(lineage_.takeLast().toMap().value(QStringLiteral("revision")).toInt());
    baseScript_ = script;
    ++baseRevision_;
    unwritten_.insert(baseRevision_, baseScript_);
    QVariantMap entry{{QStringLiteral("revision"), baseRevision_},
                      {QStringLiteral("kind"), change.kind.isEmpty() ? QStringLiteral("edit") : change.kind},
                      {QStringLiteral("utc"), NowUtc()}};
    if (!change.tabId.isEmpty()) entry.insert(QStringLiteral("tabId"), change.tabId);
    if (!change.tabName.isEmpty()) entry.insert(QStringLiteral("tabName"), change.tabName);
    if (!change.source.isEmpty()) entry.insert(QStringLiteral("source"), change.source);
    if (!change.note.isEmpty()) entry.insert(QStringLiteral("note"), change.note);
    lineage_.append(entry);
    feed_->publish({baseRevision_, baseScript_});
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
    emit changed();
}

QVariantMap Tas::record() const {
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
    baseScript_ = baseScript;
    feed_->publish({baseRevision_, baseScript_});
}

}  // namespace forevertas::app
