#pragma once

#include <QByteArray>
#include <QLocalServer>
#include <QLockFile>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

class QWindow;

namespace forevertas::app {

// One window per results folder: two on the same one would each save their
// own tabs and TASes over the other's. Starting ForeverTAS again shows the
// window already open (on another results folder, it opens as ever). Per user
// and computer.
class WindowInstance final : public QObject {
    Q_OBJECT
public:
    enum class Start {
        Go,        // no other window on this folder: go on
        Shown,     // the one open was shown: end here
        NoAnswer,  // one is open and does not answer
        Closing,   // one is closing and is not done
    };

    // folder: where the lock and the socket are (the user's own).
    explicit WindowInstance(const QString &folder = DefaultFolder(), QObject *parent = nullptr);
    ~WindowInstance() override;

    // Waits this long for a window open to answer, or to end (one being
    // closed, or replaced by this start).
    Start start(const QString &resultsRoot, int answerMs = 10000, int closingMs = 30000);
    // The window saves to another results folder from now on. False when
    // another window has it (this one keeps the folder it had).
    bool follow(const QString &resultsRoot);
    // Asked before a window is shown for another start: one that is closing
    // cannot be (the other start then waits for its end).
    void setClosing(std::function<bool()> closing) { closing_ = std::move(closing); }

    static QString DefaultFolder();

    // Another start can have the results folder from now on: the last thing before the process ends without
    // destroying this.
    void release();

signals:
    // Another start asks for this window; token: the desktop's leave to come
    // to the front (Wayland), may be empty.
    void showRequested(const QByteArray &token);

private:
    enum class Answer { None, Shown, Closing };
    QString lockPath(const QString &resultsRoot) const;
    static QString SocketName(const QString &lockPath);
    static Answer Ask(const QString &socketName, qint64 pid);
    void listen();
    void answer();

    QString folder_;
    std::unique_ptr<QLockFile> lock_;
    std::unique_ptr<QLocalServer> server_;
    std::function<bool()> closing_;
};

// ForeverTAS was started again: its window comes to the front, maximized or
// full screen as it was. token: as showRequested gives it.
void BringToFront(QWindow &window, const QByteArray &token);

}  // namespace forevertas::app
