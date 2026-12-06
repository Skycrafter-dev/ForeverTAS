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
        const qsizetype space = trimmed.indexOf(QLatin1Char(' '));
        const qsizetype dash = trimmed.indexOf(QLatin1Char('-'));
        if (space > 0 && dash > 0 && dash < space) trimmed.remove(dash, space - dash);
        kept.append(trimmed);
    }
    while (!kept.isEmpty() && kept.last().trimmed().isEmpty()) kept.removeLast();
    QString result = kept.join(QLatin1Char('\n'));
    if (!result.isEmpty()) result += QLatin1Char('\n');
    return result;
}

TasLibrary::TasLibrary(QObject *parent) : QObject(parent) {
    saveTimer_.setSingleShot(true);
    saveTimer_.setInterval(300);
    connect(&saveTimer_, &QTimer::timeout, this, &TasLibrary::flush);
    // Another results folder: the TASes in use are saved there too; the
    // others are read from there.
    connect(&AppPreferences::Instance(), &AppPreferences::resultsSavingChanged, this,
            &TasLibrary::resetToNewRoot);
}

TasLibrary::~TasLibrary() {
    flush();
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
            const QJsonObject record = ReadJson(entry.absoluteFilePath() + '/' + QLatin1String(kTasFile));
            if (record.value(QStringLiteral("mapKey")).toString() != mapKey) continue;
            auto *const tas = new Tas(entry.fileName(), this);
            const int revision = record.value(QStringLiteral("baseRevision")).toInt();
            tas->restore(record.toVariantMap(),
                         QString::fromUtf8(ReadFile(entry.absoluteFilePath() + '/' + BaseFileName(revision))));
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
    const QJsonObject session = ReadJson(sessionDirectory + QStringLiteral("/session.json"));
    const QVariantMap row = SearchSessionStore::Cycle(sessionDirectory, static_cast<std::uint64_t>(restart));
    const QString inputs = row.isEmpty() ? QString()
            : SearchSessionStore::Inputs(sessionDirectory, row.value(QStringLiteral("inputFile")).toString());
    if (session.isEmpty() || row.isEmpty() || inputs.isEmpty()) {
        if (error != nullptr) *error = QStringLiteral("This History row's inputs cannot be read.");
        return nullptr;
    }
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
    return create(values);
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

bool TasLibrary::remove(const QString &id) {
    Tas *const tas = find(id);
    if (tas == nullptr) return false;
    const QString mapKey = tas->mapKey();
    const QString folder = directory(tas);
    tases_.remove(id);
    pending_.remove(id);
    folders_.remove(id);
    // (after its writes still to come: they would bring it back)
    if (tas->stored() && !folder.isEmpty()) {
        removed_.insert(id);
        FileWriter::Instance().run([folder] { QDir(folder).removeRecursively(); });
    }
    diagnostics::Log("TAS %s: deleted", qUtf8Printable(tas->name()));
    emit tasRemoved(id, mapKey);
    tas->deleteLater();
    return true;
}

QString TasLibrary::baseAt(const Tas *tas, int revision) const {
    if (tas == nullptr) return {};
    if (revision == tas->baseRevision()) return tas->baseScript();
    QString script;
    if (tas->unwrittenBase(revision, &script)) return script;
    const auto writing = writing_.constFind(tas->id() + QLatin1Char('/') + QString::number(revision));
    if (writing != writing_.cend()) return *writing;   // (on its way to the disk)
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

void TasLibrary::flush() {
    saveTimer_.stop();
    const QSet<QString> pending = std::exchange(pending_, {});
    for (const QString &id : pending) {
        if (Tas *tas = find(id)) save(tas);
    }
    FileWriter::Instance().flush();   // the files are on the disk once flushed
}

// (the files are written by FileWriter's thread: what goes in them is taken here, on the window's)
void TasLibrary::writeBases(Tas *tas) {
    const QString folder = directory(tas);
    if (folder.isEmpty()) return;
    folders_.insert(tas->id(), folder);
    const QMap<int, QString> bases = tas->takeUnwrittenBases();
    if (bases.isEmpty()) return;
    for (auto base = bases.cbegin(); base != bases.cend(); ++base)
        writing_.insert(tas->id() + QLatin1Char('/') + QString::number(base.key()), base.value());
    QPointer<TasLibrary> self(this);
    FileWriter::Instance().run([self, folder, bases, id = tas->id(), name = tas->name()] {
        if (!QDir().mkpath(folder)) {
            diagnostics::Log("TAS %s: cannot be saved in %s", qUtf8Printable(name), qUtf8Printable(folder));
            return;   // (kept in memory, then)
        }
        for (auto base = bases.cbegin(); base != bases.cend(); ++base) {
            if (!WriteFile(folder + '/' + BaseFileName(base.key()), base.value().toUtf8()))
                diagnostics::Log("TAS %s: base revision %d cannot be saved in %s", qUtf8Printable(name), base.key(),
                                 qUtf8Printable(folder));
        }
        // on the disk now: read from there again
        QMetaObject::invokeMethod(qApp, [self, id, revisions = bases.keys()] {
            if (self == nullptr) return;
            for (const int revision : revisions) self->writing_.remove(id + QLatin1Char('/') + QString::number(revision));
        }, Qt::QueuedConnection);
    });
}

void TasLibrary::save(Tas *tas) {
    writeBases(tas);
    const QString folder = directory(tas);
    if (folder.isEmpty()) return;
    // revisions that left the lineage (edits replaced by the next one)
    QSet<QString> kept{QString::fromLatin1(kTasFile), BaseFileName(tas->baseRevision())};
    for (const QVariant &entry : tas->lineage())
        kept.insert(BaseFileName(entry.toMap().value(QStringLiteral("revision")).toInt()));
    FileWriter::Instance().run([folder, kept, baseFile = folder + '/' + BaseFileName(tas->baseRevision()),
                                base = tas->baseScript().toUtf8(),
                                record = QJsonDocument(QJsonObject::fromVariantMap(tas->record())).toJson()] {
        if (!QFileInfo(folder).isDir()) return;
        if (!QFileInfo::exists(baseFile)) WriteFile(baseFile, base);
        for (const QFileInfo &file : QDir(folder).entryInfoList({QStringLiteral("base-*.txt")}, QDir::Files)) {
            if (!kept.contains(file.fileName())) QFile::remove(file.absoluteFilePath());
        }
        WriteFile(folder + '/' + QLatin1String(kTasFile), record);
    });
}

void TasLibrary::resetToNewRoot() {
    const QHash<QString, QString> previous = folders_;
    flush();
    FileWriter::Instance().flush();   // (moved below: their files must be complete)
    for (Tas *tas : std::as_const(tases_)) {
        if (!tas->stored()) continue;
        // its revisions come along: every one its lineage names
        const QString from = previous.value(tas->id());
        const QString to = directory(tas);
        if (!from.isEmpty() && !to.isEmpty() && QFileInfo(from) != QFileInfo(to) && QDir().mkpath(to)) {
            QSet<int> revisions;
            for (const QVariant &entry : tas->lineage())
                revisions.insert(entry.toMap().value(QStringLiteral("revision")).toInt());
            for (const int revision : std::as_const(revisions)) {
                const QString target = to + '/' + BaseFileName(revision);
                const QString source = from + '/' + BaseFileName(revision);
                if (QFileInfo::exists(source) && !QFileInfo::exists(target)) QFile::copy(source, target);
            }
        }
        save(tas);
    }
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
    case LineageCountRole: return static_cast<int>(tas->lineage().size());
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
