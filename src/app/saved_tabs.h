#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include <mutex>
#include <optional>

namespace forevertas::app {

// tabs.json as this window knows it. The results folder can come back while
// the window is open (a drive connected late, a network folder): the tabs
// saved there before are then kept with the window's own, never overwritten.
class SavedTabs final {
public:
    enum class Read {
        None,        // no file
        Tabs,
        Unreadable,  // a file that is not one of ours: put aside
    };
    // What the file holds, at start.
    Read read(const QString &path, QJsonObject &tabs, QString *putAside = nullptr);
    // Saves the window's tabs. empty: nothing in them worth a tab beside
    // the ones found (one new tab). Off the window's thread.
    bool write(const QString &path, const QJsonObject &tabs, bool empty);
    // Deletes the temporary files of saves that a killed ForeverTAS or a
    // power cut stopped (tabs.json.XXXXXX beside the file).
    static void RemoveUnfinished(const QString &path);

private:
    static QString PutAside(const QString &path);
    void takeFound(const QString &path, const QByteArray &bytes);

    std::mutex mutex_;
    QString path_;
    // the file as last read or written here; none when there was none
    std::optional<QByteArray> known_;
    // tabs found in the file since that this window does not have
    QJsonObject found_;
};

}  // namespace forevertas::app
