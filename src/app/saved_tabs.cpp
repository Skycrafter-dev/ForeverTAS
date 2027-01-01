#include "app/saved_tabs.h"

#include "app/file_writer.h"
#include "diagnostics/diagnostics_log.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <utility>

namespace forevertas::app {
namespace {

const QString kTabs = QStringLiteral("tabs");
const QString kActive = QStringLiteral("activeTab");

QString IdOf(const QJsonValue &tab) {
    return tab.toObject().value(QStringLiteral("id")).toString();
}

QSet<QString> IdsOf(const QJsonArray &tabs) {
    QSet<QString> ids;
    for (const QJsonValue &tab : tabs) ids.insert(IdOf(tab));
    return ids;
}

std::optional<QJsonObject> Parse(const QByteArray &bytes) {
    const QJsonDocument document = QJsonDocument::fromJson(bytes);
    if (!document.isObject() || !document.object().value(kTabs).isArray()) return std::nullopt;
    return document.object();
}

// A name QSaveFile gives its temporary file: six random letters after the
// file's. Words are left out ("backup", "Backup", "BACKUP": a copy the user
// made), and with them the few random names that look like one.
bool IsTemporaryName(const QString &name, const QString &file) {
    if (name.size() != file.size() + 7 || !name.startsWith(file + u'.')) return false;
    bool lower = false;
    bool upperInside = false;
    for (qsizetype at = file.size() + 1; at < name.size(); ++at) {
        const char16_t letter = name.at(at).unicode();
        if (letter >= u'a' && letter <= u'z') lower = true;
        else if (letter < u'A' || letter > u'Z') return false;
        else if (at > file.size() + 1) upperInside = true;
    }
    return lower && upperInside;
}

// (one written just now can be another ForeverTAS's save, under way)
constexpr int kUnfinishedAfterSeconds = 10;

}  // namespace

void SavedTabs::RemoveUnfinished(const QString &path) {
    const QFileInfo file(path);
    const QDateTime limit = QDateTime::currentDateTime().addSecs(-kUnfinishedAfterSeconds);
    int removed = 0;
    for (const QFileInfo &entry : QDir(file.absolutePath()).entryInfoList({file.fileName() + QStringLiteral(".??????")},
                                                                          QDir::Files | QDir::Hidden | QDir::NoSymLinks)) {
        if (IsTemporaryName(entry.fileName(), file.fileName()) && entry.lastModified() < limit &&
            QFile::remove(entry.absoluteFilePath()))
            ++removed;
    }
    if (removed > 0) diagnostics::Log("tabs: %d unfinished save(s) of an earlier session deleted", removed);
}

QString SavedTabs::PutAside(const QString &path) {
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    for (int copy = 0; copy < 100; ++copy) {
        const QString aside = path + QStringLiteral(".unreadable-") + stamp +
                (copy > 0 ? QStringLiteral("-%1").arg(copy) : QString());
        if (QFileInfo::exists(aside)) continue;
        if (!QFile::rename(path, aside)) break;
        diagnostics::Log("tabs: %s cannot be read, kept as %s", qUtf8Printable(path), qUtf8Printable(aside));
        return aside;
    }
    diagnostics::Log("tabs: %s can neither be read nor put aside", qUtf8Printable(path));
    return {};
}

SavedTabs::Read SavedTabs::read(const QString &path, QJsonObject &tabs, QString *putAside) {
    std::lock_guard lock(mutex_);
    path_ = path;
    known_.reset();
    found_ = {};
    tabs = {};
    QFile file(path);
    if (!file.exists()) return Read::None;
    if (file.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = file.readAll();
        if (const std::optional<QJsonObject> parsed = Parse(bytes)) {
            known_ = bytes;
            tabs = *parsed;
            return Read::Tabs;
        }
        file.close();
    }
    const QString aside = PutAside(path);
    if (putAside != nullptr) *putAside = aside;
    return Read::Unreadable;
}

void SavedTabs::takeFound(const QString &path, const QByteArray &bytes) {
    const std::optional<QJsonObject> parsed = Parse(bytes);
    if (!parsed) {
        PutAside(path);
        return;
    }
    QJsonArray tabs = found_.value(kTabs).toArray();
    QSet<QString> ids = IdsOf(tabs);
    for (const QJsonValue &tab : parsed->value(kTabs).toArray()) {
        const QString id = IdOf(tab);
        if (id.isEmpty() || ids.contains(id)) continue;
        ids.insert(id);
        tabs.append(tab);
    }
    found_ = {{kTabs, tabs}, {kActive, parsed->value(kActive)}};
    diagnostics::Log("tabs: %s was saved elsewhere since: its tabs are kept too", qUtf8Printable(path));
}

bool SavedTabs::write(const QString &path, const QJsonObject &tabs, bool empty) {
    std::lock_guard lock(mutex_);
    if (path != path_) {
        // another results folder, chosen in Preferences: the tabs go there
        path_ = path;
        known_.reset();
        found_ = {};
    } else if (QFile file(path); file.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = file.readAll();
        file.close();
        if (!known_ || bytes != *known_) takeFound(path, bytes);
    }
    QJsonObject saved = tabs;
    QJsonArray all = tabs.value(kTabs).toArray();
    const QSet<QString> own = IdsOf(all);
    QJsonArray others;
    for (const QJsonValue &tab : found_.value(kTabs).toArray()) {
        if (!own.contains(IdOf(tab))) others.append(tab);
    }
    if (!others.isEmpty()) {
        if (empty) {
            all = others;
            saved.insert(kActive, found_.value(kActive));
        } else {
            for (const QJsonValue &tab : std::as_const(others)) all.append(tab);
        }
        saved.insert(kTabs, all);
    }
    const QByteArray bytes = QJsonDocument(saved).toJson();
    if (!FileWriter::WriteNow(path, bytes)) {
        diagnostics::Log("tabs: cannot be saved in %s", qUtf8Printable(path));
        return false;
    }
    known_ = bytes;
    return true;
}

}  // namespace forevertas::app
