#include "app/tas_library.h"

#include "app/app_preferences.h"
#include "app/file_writer.h"
#include "app/search_session_store.h"
#include "diagnostics/diagnostics_log.h"
#include "mutations/input_event_formatter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QSaveFile>

#include <algorithm>

namespace forevertas::app {
namespace {

constexpr char kTasFile[] = "tas.json";

QString BaseFileName(int revision) {
    return QStringLiteral("base-%1.txt").arg(revision, 6, 10, QLatin1Char('0'));
}

bool WriteFile(const QString &path, const QByteArray &bytes) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QByteArray ReadFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QJsonObject ReadJson(const QString &path) {
    const QJsonDocument document = QJsonDocument::fromJson(ReadFile(path));
    return document.isObject() ? document.object() : QJsonObject();
}

QString TasesDirectory(const QString &mapKey, const QString &mapName) {
    return SearchSessionStore::MapDirectory(mapKey, mapName) + QStringLiteral("/tases");
}

// A line's commands: their earliest and latest times (nullopt: no command).
std::optional<std::pair<qint64, qint64>> LineTimes(const QString &line) {
    const InputScriptParseResult parsed = ParseInputScript(line.toStdString());
    if (!parsed || parsed.commands.empty()) return std::nullopt;
    qint64 first = parsed.commands.front().userTimeMs;
    qint64 last = first;
    for (const ParsedInputCommand &command : parsed.commands) {
        first = std::min<qint64>(first, command.userTimeMs);
        last = std::max<qint64>(last, command.userTimeMs);
    }
    return std::pair{first, last};
}

}  // namespace

QString CutInputScript(const QString &script, qint64 atMs) {
    QStringList kept;
    for (const QString &line : script.split(QLatin1Char('\n'))) {
        const auto times = LineTimes(line);
        if (!times) {
            kept.append(line);   // a comment or a blank line
            continue;
        }
        if (times->first >= atMs) continue;
        if (times->second < atMs) {
            kept.append(line);
            continue;
        }
        // a range that goes on past the moment: its start only
        QString trimmed = line.trimmed();
        // (its time ends at a space or a tab, as the parser reads it)
        const qsizetype space = std::distance(
                trimmed.cbegin(), std::find_if(trimmed.cbegin(), trimmed.cend(),
                                               [](QChar character) { return character.isSpace(); }));
        const qsizetype dash = trimmed.indexOf(QLatin1Char('-'));
        if (dash > 0 && dash < space) trimmed.remove(dash, space - dash);
        kept.append(trimmed);
    }
    while (!kept.isEmpty() && kept.last().trimmed().isEmpty()) kept.removeLast();
    QString result = kept.join(QLatin1Char('\n'));
    if (!result.isEmpty()) result += QLatin1Char('\n');
    return result;
}

TasLibrary::TasLibrary(QObject *parent) : QObject(parent), root_(SearchSessionStore::Root()) {
    saveTimer_.setSingleShot(true);
    saveTimer_.setInterval(300);
    // Submit debounced writes; only an explicit flush/shutdown joins the writer.
    connect(&saveTimer_, &QTimer::timeout, this, &TasLibrary::queuePending);
    // Another results folder: the TASes in use are saved there too; the
    // others are read from there.
    connect(&AppPreferences::Instance(), &AppPreferences::resultsSavingChanged, this,
            &TasLibrary::resetToNewRoot);
}

TasLibrary::~TasLibrary() {
    flush();
}

QList<Tas *> TasLibrary::knownTasesForComparison(const QString &mapKey) const {
    QList<Tas *> out;
    for (auto *tas : tases_) {
        if (!tas || tas->mapKey() != mapKey || tas->comparisonBaseStamp().isEmpty()) continue;
        out.append(tas);
        if (out.size() > 32) return {}; // Don't silently truncate ambiguous names.
    }
    std::sort(out.begin(),out.end(),[](const Tas *a,const Tas *b){return a->id() < b->id();});
    return out;
}

Tas *TasLibrary::find(const QString &id) const {
    return tases_.value(id, nullptr);
}

QList<Tas *> TasLibrary::tasesForMap(const QString &mapKey) {
    if (mapKey.isEmpty()) return {};
    if (!loadedMaps_.contains(mapKey)) {
        loadedMaps_.insert(mapKey);
        const QDir directory(TasesDirectory(mapKey, {}));
        for (const QFileInfo &entry : directory.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            // (those in memory are as they are; a deleted one may not be gone from the disk yet)
            if (tases_.contains(entry.fileName()) || removed_.contains(entry.fileName())) continue;
            auto record = ReadJson(entry.absoluteFilePath() + '/' + QLatin1String(kTasFile));
            if (record.value(QStringLiteral("mapKey")).toString() != mapKey) continue;
            auto *const tas = new Tas(entry.fileName(), this);
            const int revision = record.value(QStringLiteral("baseRevision")).toInt();
            const int count = int(record.take(QStringLiteral("lineage")).toArray().size());
            record.remove(QStringLiteral("defaultSetup"));
            tas->restoreIndex(record.toVariantMap(), count, entry.absoluteFilePath() + '/' + QLatin1String(kTasFile),
                              entry.absoluteFilePath() + '/' + BaseFileName(revision));
            tas->setStored(true);
            tases_.insert(tas->id(), tas);
            folders_.insert(tas->id(), entry.absoluteFilePath());
            watch(tas);
        }
    }
    QList<Tas *> result;
    for (Tas *tas : std::as_const(tases_)) {
        if (tas->mapKey() == mapKey && tas->stored()) result.append(tas);
    }
    std::sort(result.begin(), result.end(), [](const Tas *left, const Tas *right) {
        return left->createdUtc() != right->createdUtc() ? left->createdUtc() < right->createdUtc()
                                                         : left->id() < right->id();
    });
    return result;
}

Tas *TasLibrary::load(const QString &mapKey, const QString &id) {
    if (Tas *known = find(id)) return known;
    tasesForMap(mapKey);
    return find(id);
}

void TasLibrary::watch(Tas *tas) {
    connect(tas, &Tas::payloadReadFailed, this, &TasLibrary::saveFailed);
    connect(tas, &Tas::baseChanged, this, [this, tas] {
        if (tas->stored()) writeBases(tas);
    });
    connect(tas, &Tas::changed, this, [this, tas] {
        if (tas->stored()) scheduleSave(tas);
        emit tasChanged(tas);
    });
}

Tas *TasLibrary::create(const NewTas &values) {
    auto *const tas = new Tas(Tas::NewId(), this);
    tas->initialize(freeName(values.mapKey, values.name), values.origin);
    tas->setMap(values.scenarioPath, values.mapKey, values.mapName);
    tas->setValidationSeed(values.validationSeed);
    tas->setDefaultSetup(values.defaultSetup);
    tas->setBase(values.baseScript,
                 {values.kind, values.tabId, values.tabName, values.source, {}});
    tases_.insert(tas->id(), tas);
    tas->setStored(true);
    watch(tas);
    save(tas);
    diagnostics::Log("TAS %s: new on %s (%s)", qUtf8Printable(tas->name()),
                     qUtf8Printable(values.mapName), qUtf8Printable(values.kind));
    emit tasAdded(tas);
    return tas;
}

Tas *TasLibrary::branch(Tas *source, qint64 atMs, const QString &name) {
    if (source == nullptr || source->mapKey().isEmpty()) return nullptr;
    NewTas values;
    values.mapKey = source->mapKey();
    values.mapName = source->mapName();
    values.scenarioPath = source->scenarioPath();
    values.validationSeed = source->validationSeed();
    values.name = name.trimmed().isEmpty() ? source->name() : name;
    values.baseScript = atMs < 0 ? source->baseScript() : CutInputScript(source->baseScript(), atMs);
    values.kind = QStringLiteral("branch");
    QVariantMap origin{{QStringLiteral("tasId"), source->id()},
                       {QStringLiteral("tasName"), source->name()},
                       {QStringLiteral("revision"), source->baseRevision()}};
    if (atMs >= 0) origin.insert(QStringLiteral("atMs"), atMs);
    values.source = origin;
    values.origin = origin;
    values.defaultSetup = source->defaultSetup();
    return create(values);
}

Tas *TasLibrary::fromHistory(const QString &sessionDirectory, qint64 restart, const QString &name,
                             QString *error) {
    auto values = prepareHistoryCopy(sessionDirectory, restart, name, error);
    return values ? create(*values) : nullptr;
}

std::optional<TasLibrary::NewTas> TasLibrary::prepareHistoryCopy(
        const QString &sessionDirectory, qint64 restart, const QString &name,
        QString *error, const QVariantMap *expectedRecord) const {
    const auto fail = [&](QString why) -> std::optional<NewTas> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    if (restart < 0 || sessionDirectory.isEmpty()) return fail(QStringLiteral("Choose a saved History result."));
    constexpr qint64 maxHistoryBytes = 1024 * 1024;
    const auto directory = QFileInfo(sessionDirectory).canonicalFilePath();
    const auto sessionPath = sessionDirectory + QStringLiteral("/session.json");
    const auto cyclePath = sessionDirectory + QStringLiteral("/restart-%1.json").arg(restart, 6, 10, QLatin1Char('0'));
    const auto containedFile = [&](const QString &path) {
        const QFileInfo f(path);
        return f.isFile() && !f.isSymLink() && f.size() > 0 && f.size() <= maxHistoryBytes &&
               f.canonicalPath() == directory;
    };
    if (expectedRecord) {
        const auto root = QFileInfo(SearchSessionStore::Root()).canonicalFilePath();
        if (root.isEmpty() || !directory.startsWith(root + QLatin1Char('/')) ||
            !containedFile(sessionPath) || !containedFile(cyclePath))
            return fail(QStringLiteral("That result is not available in local History."));
    }
    const QJsonObject session = ReadJson(sessionPath);
    const QVariantMap row = SearchSessionStore::Cycle(sessionDirectory, static_cast<std::uint64_t>(restart));
    if (session.isEmpty() || row.isEmpty())
        return fail(QStringLiteral("That saved result is no longer available."));
    const auto fileName = row.value(QStringLiteral("inputFile")).toString();
    QString inputs;
    if (expectedRecord) {
        if (row != *expectedRecord || row.value(QStringLiteral("running")).toBool() ||
            row.value(QStringLiteral("aborted")).toBool())
            return fail(QStringLiteral("The saved result changed or is not complete."));
        const auto filePath = sessionDirectory + QLatin1Char('/') + fileName;
        if (QFileInfo(fileName).fileName() != fileName || !fileName.endsWith(QStringLiteral(".txt")) ||
            !containedFile(filePath))
            return fail(QStringLiteral("The saved inputs are missing or outside local History."));
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly)) return fail(QStringLiteral("The saved inputs cannot be read."));
        const auto bytes = file.read(maxHistoryBytes + 1);
        if (bytes.size() > maxHistoryBytes || !file.atEnd())
            return fail(QStringLiteral("These saved inputs exceed the local copy limit."));
        inputs = QString::fromUtf8(bytes);
        if (inputs.toUtf8() != bytes || inputs.contains(QChar::Null) || !ParseInputScript(inputs.toStdString()))
            return fail(QStringLiteral("The saved inputs are not a valid native run."));
    } else {
        inputs = SearchSessionStore::Inputs(sessionDirectory, fileName);
    }
    if (inputs.isEmpty()) return fail(QStringLiteral("This History row’s inputs cannot be read."));
    NewTas values;
    values.mapKey = session.value(QStringLiteral("mapKey")).toString();
    values.mapName = session.value(QStringLiteral("mapName")).toString();
    const Tas *const parent = find(session.value(QStringLiteral("tasId")).toString());
    values.scenarioPath = parent != nullptr ? parent->scenarioPath()
                                            : session.value(QStringLiteral("replayPath")).toString();
    if (parent != nullptr) values.validationSeed = parent->validationSeed();
    if (session.contains(QStringLiteral("validationSeed")))
        values.validationSeed =
                static_cast<std::uint32_t>(session.value(QStringLiteral("validationSeed")).toInteger());
    values.name = name.trimmed().isEmpty()
            ? QStringLiteral("%1 restart %2")
                      .arg(session.value(QStringLiteral("tasName")).toString(QStringLiteral("TAS")))
                      .arg(restart)
            : name;
    values.baseScript = inputs;
    values.kind = QStringLiteral("history");
    const QVariantMap origin{{QStringLiteral("session"), sessionDirectory},
                             {QStringLiteral("restart"), restart},
                             {QStringLiteral("tasId"), session.value(QStringLiteral("tasId")).toString()},
                             {QStringLiteral("tasName"), session.value(QStringLiteral("tasName")).toString()}};
    values.source = origin;
    values.origin = origin;
    if (parent != nullptr) values.defaultSetup = parent->defaultSetup();
    return values;
}

void TasLibrary::adopt(Tas *tas) {
    if (tas == nullptr || tas->stored() || tas->mapKey().isEmpty()) return;
    tasesForMap(tas->mapKey());
    tas->setParent(this);
    tas->setName(freeName(tas->mapKey(), tas->name()));
    tases_.insert(tas->id(), tas);
    tas->setStored(true);
    watch(tas);
    save(tas);
    emit tasAdded(tas);
}

bool TasLibrary::remove(const QString &id, const std::vector<QObject *> &users) {
    Tas *const tas = find(id);
    if (tas == nullptr) return false;
    const QString mapKey = tas->mapKey();
    const QString folder = directory(tas);
    tases_.remove(id);
    pending_.remove(id);
    folders_.remove(id);
    writing_.remove(id);
    latestSave_.remove(id);
    // (after its writes still to come: they would bring it back)
    if (tas->stored() && !folder.isEmpty()) {
        removed_.insert(id);
        FileWriter::Instance().run([folder] { QDir(folder).removeRecursively(); });
    }
    diagnostics::Log("TAS %s: deleted", qUtf8Printable(tas->name()));
    // (what a closing tab still changes in it is not saved: that would bring it back)
    disconnect(tas, nullptr, this, nullptr);
    emit tasRemoved(id, mapKey);
    if (users.empty()) {
        tas->deleteLater();
        return true;
    }
    const auto left = std::make_shared<std::size_t>(users.size());
    for (QObject *const user : users) {
        connect(user, &QObject::destroyed, tas, [tas, left] {
            if (--*left == 0u) tas->deleteLater();
        });
    }
    return true;
}

QString TasLibrary::baseAt(const Tas *tas, int revision) const {
    if (tas == nullptr) return {};
    if (revision == tas->baseRevision()) return tas->baseScript();
    QString script;
    if (tas->unwrittenBase(revision, &script)) return script;
    const auto staged = writing_.constFind(tas->id());
    if (staged != writing_.cend() && staged->contains(revision)) return staged->value(revision);
    return QString::fromUtf8(ReadFile(directory(tas) + '/' + BaseFileName(revision)));
}

QString TasLibrary::freeName(const QString &mapKey, const QString &name) {
    const QString wanted = name.trimmed().isEmpty() ? QStringLiteral("TAS") : name.trimmed();
    QSet<QString> used;
    for (const Tas *tas : tasesForMap(mapKey)) used.insert(tas->name());
    if (!used.contains(wanted)) return wanted;
    for (int number = 2;; ++number) {
        const QString candidate = QStringLiteral("%1 %2").arg(wanted).arg(number);
        if (!used.contains(candidate)) return candidate;
    }
}

QString TasLibrary::directory(const Tas *tas) const {
    if (tas == nullptr || tas->mapKey().isEmpty()) return {};
    return TasesDirectory(tas->mapKey(), tas->mapName()) + '/' + tas->id();
}

void TasLibrary::scheduleSave(Tas *tas) {
    pending_.insert(tas->id());
    saveTimer_.start();
}

void TasLibrary::queuePending() {
    saveTimer_.stop();
    for (auto it = latestSave_.cbegin(); it != latestSave_.cend(); ++it)
        if (it.value()->load()) pending_.insert(it.key());
    const QSet<QString> pending = std::exchange(pending_, {});
    for (const QString &id : pending) {
        if (Tas *tas = find(id)) save(tas);
    }
}

void TasLibrary::flush() {
    queuePending();
    FileWriter::Instance().flush();   // the files are on the disk once flushed
}

void TasLibrary::writeBases(Tas *tas) {
    const auto bases = tas->takeUnwrittenBases();
    if (bases.isEmpty()) return;
    auto &staged = writing_[tas->id()];
    staged.insert(bases);
    const auto folder = directory(tas);
    // Keep individual revisions usable immediately, even before the debounced metadata
    // save. Their bytes stay staged so the transaction can retry any failed early write.
    FileWriter::Instance().run([folder, bases] {
        if (folder.isEmpty() || !QDir().mkpath(folder)) return;
        for (auto it = bases.cbegin(); it != bases.cend(); ++it)
            WriteFile(folder + '/' + BaseFileName(it.key()), it.value().toUtf8());
    });
    // Consecutive edits coalesce. A queued snapshot has its own immutable copy.
    const int previous = tas->baseRevision() - 1;
    const auto lineage = tas->lineage();
    if (previous > 0 && (lineage.size() < 2 ||
        lineage.at(lineage.size() - 2).toMap().value(QStringLiteral("revision")).toInt() != previous))
        staged.remove(previous);
}

void TasLibrary::save(Tas *tas) {
    writeBases(tas);
    const auto folder = directory(tas);
    if (folder.isEmpty()) return;
    const auto id = tas->id();
    folders_.insert(id, folder);
    QSet<int> revisions{tas->baseRevision()};
    for (const auto &entry : tas->lineage())
        revisions.insert(entry.toMap().value(QStringLiteral("revision")).toInt());
    const auto staged = writing_.value(id);
    auto failed = std::make_shared<std::atomic_bool>(false);
    latestSave_.insert(id, failed);
    QPointer<TasLibrary> self(this);
    const auto snapshot = tas->record();
    if (snapshot.isEmpty()) {
        failed->store(true);
        emit saveFailed(tr("Could not read the previous save for %1. Your edits have not overwritten it.").arg(tas->name()));
        return;
    }
    FileWriter::Instance().run([self, id, folder, revisions, staged, failed, serial = tas->editSerial(),
                                current = tas->baseRevision(), base = tas->residentBase(),
                                name = tas->name(),
                                record = QJsonDocument(QJsonObject::fromVariantMap(snapshot)).toJson()] {
        // Only the metadata commit makes this new generation visible. If a regular Base file
        // or the metadata cannot be committed, keep the old generation (including its Base).
        auto commit = [&] {
            if (!QDir().mkpath(folder)) return false;
            QSet<QString> kept;
            for (const auto revision : revisions) {
                const auto file = BaseFileName(revision);
                const auto path = folder + '/' + file;
                kept.insert(file);
                if (const auto it = staged.constFind(revision); it != staged.cend()) {
                    const auto wanted = it.value().toUtf8();
                    QFile old(path);
                    const bool stagedOnDisk = QFileInfo(path).isFile() && old.open(QIODevice::ReadOnly) &&
                                              old.size() == wanted.size() && old.readAll() == wanted &&
                                              old.error() == QFileDevice::NoError;
                    old.close();
                    if (!stagedOnDisk && !WriteFile(path, wanted)) return false;
                } else if (!QFileInfo(path).isFile()) {
                    if (revision == current) {
                        if (!base || !WriteFile(path, base->toUtf8())) return false;
                    } else {
                        // an older one that is gone (deleted by hand, left on a drive that
                        // went away) can't come back: that must not refuse the new ones
                        diagnostics::Log("TAS %s: %s is missing in %s", qUtf8Printable(name),
                                         qUtf8Printable(file), qUtf8Printable(folder));
                    }
                }
            }
            if (!WriteFile(folder + '/' + QLatin1String(kTasFile), record)) return false;
            for (const auto &f : QDir(folder).entryInfoList({QStringLiteral("base-*.txt")}, QDir::Files))
                if (!kept.contains(f.fileName())) QFile::remove(f.absoluteFilePath());
            return true;
        };
        const bool ok = commit();
        failed->store(!ok);
        if (!ok) diagnostics::Log("TAS %s: autosave failed in %s; previous save retained",
                                  qUtf8Printable(name), qUtf8Printable(folder));
        QMetaObject::invokeMethod(qApp, [self, id, staged, failed, name, folder, current, serial, ok] {
            if (!self || self->latestSave_.value(id) != failed) return;
            if (!ok) {
                emit self->saveFailed(tr("Could not save %1. Your edits are still in memory. Check your results folder and free space.").arg(name));
                return;
            }
            self->latestSave_.remove(id);
            if (auto *tas = self->find(id))
                tas->markCommitted(serial, folder + '/' + QLatin1String(kTasFile),
                                   folder + '/' + BaseFileName(current));
            auto it = self->writing_.find(id);
            if (it == self->writing_.end()) return;
            for (auto rev = staged.cbegin(); rev != staged.cend(); ++rev) it->remove(rev.key());
            if (it->isEmpty()) self->writing_.erase(it);
        }, Qt::QueuedConnection);
    });
}

void TasLibrary::resetToNewRoot() {
    const QString root = SearchSessionStore::Root();
    if (root == root_) return;
    root_ = root;
    const QHash<QString, QString> previous = folders_;
    FileWriter::Instance().flush();   // (copied below: their files must be complete)
    QStringList left;   // the TASes with revisions that stay behind
    QSet<const Tas *> gone;   // not in use and out of reach: nothing of them to save there
    for (Tas *tas : std::as_const(tases_)) {
        if (!tas->stored()) continue;
        // its revisions come along: every one its lineage names
        const QString from = previous.value(tas->id());
        const QString to = directory(tas);
        // (as texts: to QFileInfo, two folders that are not there are the same)
        if (from.isEmpty() || to.isEmpty() || QDir::cleanPath(from) == QDir::cleanPath(to)) continue;
        if (!QFileInfo(from).isDir() && !tas->residentBase()) {
            gone.insert(tas);
            continue;
        }
        if (QDir().mkpath(to)) {
            QSet<int> revisions;
            for (const QVariant &entry : tas->lineage())
                revisions.insert(entry.toMap().value(QStringLiteral("revision")).toInt());
            const QMap<int, QString> staged = writing_.value(tas->id());
            const bool folderGone = !QFileInfo(from).isDir();
            bool behind = false;
            for (const int revision : std::as_const(revisions)) {
                const QString target = to + '/' + BaseFileName(revision);
                const QString source = from + '/' + BaseFileName(revision);
                if (QFileInfo::exists(target) || staged.contains(revision)) continue;
                if (QFileInfo::exists(source) ? QFile::copy(source, target) : !folderGone) continue;
                if (revision == tas->baseRevision() && tas->residentBase()) continue;   // (saved below)
                diagnostics::Log("TAS %s: %s could not be copied from %s to %s", qUtf8Printable(tas->name()),
                                 qUtf8Printable(BaseFileName(revision)), qUtf8Printable(from), qUtf8Printable(to));
                behind = true;
            }
            if (behind) left.append(tas->name());
        }
    }
    flush();
    for (Tas *tas : std::as_const(tases_)) {
        if (tas->stored() && !gone.contains(tas)) save(tas);
    }
    if (!left.isEmpty())
        emit saveFailed(tr("Older versions of the base inputs could not be copied to the new results folder, "
                           "and are only in the previous one: %1.").arg(left.join(QStringLiteral(", "))));
    loadedMaps_.clear();
}

TasListModel::TasListModel(TasLibrary &library, QObject *parent)
    : QAbstractListModel(parent), library_(library) {
    connect(&library_, &TasLibrary::tasAdded, this, [this](Tas *tas) {
        if (tas->mapKey() == mapKey_) reload();
    });
    connect(&library_, &TasLibrary::tasRemoved, this, [this](const QString &, const QString &mapKey) {
        if (mapKey == mapKey_) reload();
    });
    connect(&library_, &TasLibrary::tasChanged, this, [this](Tas *tas) {
        for (int row = 0; row < rows_.size(); ++row) {
            if (rows_.at(row) == tas) emit dataChanged(index(row), index(row));
        }
    });
}

void TasListModel::setMapKey(const QString &mapKey) {
    if (mapKey_ == mapKey) return;
    mapKey_ = mapKey;
    reload();
    emit mapKeyChanged();
}

void TasListModel::reload() {
    beginResetModel();
    rows_.clear();
    for (Tas *tas : library_.tasesForMap(mapKey_)) rows_.append(tas);
    endResetModel();
    emit countChanged();
}

int TasListModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant TasListModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= rows_.size()) return {};
    const Tas *const tas = rows_.at(index.row());
    if (tas == nullptr) return {};
    switch (role) {
    case IdRole: return tas->id();
    case Qt::DisplayRole:
    case NameRole: return tas->name();
    case TasRole: return QVariant::fromValue(const_cast<Tas *>(tas));
    case BaseRevisionRole: return tas->baseRevision();
    case CreatedRole: return tas->createdUtc();
    case OriginRole: return tas->origin();
    case LineageCountRole: return tas->lineageCount();
    default: return {};
    }
}

QHash<int, QByteArray> TasListModel::roleNames() const {
    return {{IdRole, "id"}, {NameRole, "name"}, {TasRole, "tas"}, {BaseRevisionRole, "baseRevision"},
            {CreatedRole, "createdUtc"}, {OriginRole, "origin"}, {LineageCountRole, "lineageCount"}};
}

Tas *TasListModel::at(int row) const {
    return row >= 0 && row < rows_.size() ? rows_.at(row).data() : nullptr;
}

}  // namespace forevertas::app
