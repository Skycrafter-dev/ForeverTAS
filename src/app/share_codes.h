#ifndef FOREVERTAS_APP_SHARE_CODES_H
#define FOREVERTAS_APP_SHARE_CODES_H

// Run codes and settings codes in the window (docs/TABS.md, "Run codes and
// settings codes"): copying them (a TAS's base, a History row, a tab's
// best, a tab's setup), and pasting or dropping one: read, shown, checked
// (a run code is replayed on its map, built in memory), and only then, once
// confirmed, opened or applied. Built-in setups are settings codes shipped
// with the app, applied the same way.

#include "share/share_code.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

namespace forevertas::app {

class TabManager;

class ShareCodes final : public QObject {
    Q_OBJECT
    // How many run codes are being made (copying one simulates its run).
    Q_PROPERTY(int making READ making NOTIFY makingChanged)
    // What the last paste read (empty when nothing waits for a choice):
    // ShareTextPreview's keys, plus source ("clipboard", a file name, a
    // built-in setup's name; "drop" for dropped text) and characters; for a run code, check:
    // {state: "large" (waits for checkRun) | "checking" | "ready" | "failed" | "canceled", message,
    // progress (0..1)} and, once checked, mapKey, mapName, knownMap,
    // tases: [{id, name, sameStart}], activeTabEmpty, activeTabSearching,
    // activeTasId, activeMapKey, activeMapName.
    Q_PROPERTY(QVariantMap pending READ pending NOTIFY pendingChanged)
    // A pasted text is being read (off the UI thread).
    Q_PROPERTY(bool reading READ reading NOTIFY readingChanged)

public:
    // Discord's limit for one message; a longer paste becomes message.txt.
    static constexpr int kChatMessageLimit = 2000;

    explicit ShareCodes(TabManager &tabs, QObject *parent = nullptr);
    ~ShareCodes() override;

    int making() const { return making_; }
    QVariantMap pending() const { return pending_; }
    bool reading() const { return reading_; }

    // The validation seed a run on this map file starts from: the seed given,
    // else the file's (a replay's own; 0 for a challenge). None when the file
    // cannot be read.
    std::optional<std::uint32_t> effectiveSeed(const QString &scenarioPath,
                                               std::optional<std::uint32_t> seed) const;

    // The app closes: a run being simulated for a code, or for the check of
    // one, ends (it can be hours of race time), and no other starts.
    void requestShutdown();

    // ---- copying ----
    // A run code is made off the UI thread (its run is simulated):
    // runCodeReady(request, text, error) follows; the copy functions then
    // put it on the clipboard and say copied(notice). Each returns the
    // request's number, -1 when there is nothing to make it from
    // (copyFailed says why).
    Q_INVOKABLE int copyRunCodeOfTas(const QString &tasId);
    Q_INVOKABLE int copyRunCodeOfHistory(const QString &sessionDirectory, qint64 restart);
    Q_INVOKABLE int copyRunCodeOfBest(int tabIndex);
    Q_INVOKABLE int runCodeOfTas(const QString &tasId);
    Q_INVOKABLE int runCodeOfHistory(const QString &sessionDirectory, qint64 restart);
    Q_INVOKABLE int runCodeOfBest(int tabIndex);
    // A settings code is made at once.
    Q_INVOKABLE QString settingsCodeOfTab(int tabIndex) const;
    Q_INVOKABLE bool copySettingsCodeOfTab(int tabIndex);

    // ---- pasting ----
    // Reads a code: the clipboard's text, any text, a dropped file (a text
    // file such as Discord's message.txt; a dropped replay or map asks to be
    // opened instead, openRequested). The text is read off the UI thread
    // (reading): pasted(pending) follows when it is a code,
    // pasteRefused(reason) when not; false when it is refused at once. A new
    // read or cancelPaste drops one in progress. A run code is checked next
    // (pending.check). Nothing changes until openRun or applySettings.
    Q_INVOKABLE bool pasteClipboard();
    Q_INVOKABLE bool readText(const QString &text, const QString &source = QString());
    Q_INVOKABLE bool readFile(const QUrl &file);
    // Drops what was read (and stops its check).
    Q_INVOKABLE void cancelPaste();
    // Starts the check of a pending run code whose map is large
    // (pending.check.state "large": it waits to be asked).
    Q_INVOKABLE bool checkRun();
    // What applying the pending settings code to a tab changes:
    // [{part, from, to}], sentences for the confirmation.
    Q_INVOKABLE QVariantList settingsDifferences(int tabIndex) const;
    // The pending run code, checked, opened: tasChoice "new" (a new TAS) or
    // a TAS of its map with the same start (its base becomes the run's
    // inputs); in a new tab or the shown one. The tab's index, -1 when it
    // cannot (pasteRefused says why).
    Q_INVOKABLE int openRun(const QString &tasChoice, bool newTab);
    // The pending settings code applied to a tab, and saved as its TAS's
    // default setup when saveToTas.
    Q_INVOKABLE bool applySettings(int tabIndex, bool saveToTas);

    // ---- built-in setups ----
    // [{id, name, description, code}]: settings codes that come with the
    // app. useBuiltInSetup reads one like a paste (pasted follows).
    Q_INVOKABLE QVariantList builtInSetups() const;
    Q_INVOKABLE bool useBuiltInSetup(const QString &id);

    // A sentence for a copied code: what it is, its length, and whether
    // it fits a chat message.
    static QString CopiedMessage(const QString &what, int characters);

signals:
    void makingChanged();
    void readingChanged();
    void runCodeReady(int request, const QString &text, const QString &error);
    // {what, characters, overLimit, message}
    void copied(const QVariantMap &notice);
    void copyFailed(const QString &reason);
    void pendingChanged();
    void pasted(const QVariantMap &pending);
    void pasteRefused(const QString &reason);
    // A pasted code was opened or applied.
    void used(const QString &message);
    // A dropped replay or map, to open as from File > Open.
    void openRequested(const QString &path);

private:
    struct RunSource {
        QString scenarioPath;
        std::optional<std::uint32_t> validationSeed;
        QString inputs;
        std::uint32_t horizonMs = 0u;
        QString what;  // for the notice: "Run code of TAS 'Main'"...
    };
    int makeRunCode(const RunSource &source, bool copy);
    bool runSourceOfTas(const QString &tasId, RunSource *source, QString *error) const;
    bool runSourceOfHistory(const QString &sessionDirectory, qint64 restart, RunSource *source,
                            QString *error) const;
    bool runSourceOfBest(int tabIndex, RunSource *source, QString *error) const;
    void copyText(const QString &what, const QString &text);
    bool startRead(const QString &text, const QString &source, const QVariantMap &extra);
    void finishRead(std::uint64_t generation, const std::shared_ptr<share::ParsedShareText> &parsed,
                    const QString &source, const QString &from, int characters, bool looksLikeCode,
                    const QVariantMap &extra);
    void setReading(bool reading);
    void startRunCheck();
    void finishRunCheck(std::uint64_t generation, int status, const QString &message, bool canceled,
                        const QString &mapKey, const QString &mapName);
    void setCheck(const QVariantMap &check);

    TabManager &tabs_;
    int nextRequest_ = 1;
    int making_ = 0;
    bool closing_ = false;
    // The run codes being made, all of them: cancelled when the app closes.
    const std::shared_ptr<std::atomic<bool>> makeCancelled_ = std::make_shared<std::atomic<bool>>(false);
    QVariantMap pending_;
    // What the pending paste decoded to, shared with its check (never copied).
    std::shared_ptr<const share::DecodedShareCode> pendingCode_;
    std::uint64_t readGeneration_ = 0u;
    bool reading_ = false;
    std::uint64_t checkGeneration_ = 0u;
    std::shared_ptr<std::atomic<bool>> checkCancelled_;
    std::shared_ptr<std::atomic<std::uint32_t>> checkReachedMs_;
    QTimer checkProgress_;
    mutable QHash<QString, std::uint32_t> fileSeeds_;
};

}  // namespace forevertas::app

#endif
