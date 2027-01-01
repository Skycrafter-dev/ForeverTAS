#include "app/window_instance.h"

#include "diagnostics/diagnostics_log.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QThread>
#include <QWindow>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace forevertas::app {
namespace {

constexpr char kShow[] = "show ";
constexpr char kShown[] = "shown\n";
constexpr char kClosing[] = "closing\n";

// The same folder written another way (a link, other letter cases) is the same.
QString SameFolder(const QString &root) {
    const QFileInfo info(root);
    const QString canonical = info.canonicalFilePath();
    const QString path = canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
#if defined(Q_OS_WIN)
    return path.toLower();
#else
    return path;
#endif
}

}  // namespace

WindowInstance::WindowInstance(const QString &folder, QObject *parent) : QObject(parent), folder_(folder) {}

WindowInstance::~WindowInstance() = default;

void WindowInstance::release() {
    server_.reset();
    lock_.reset();
}

QString WindowInstance::DefaultFolder() {
#if defined(Q_OS_WIN)
    return QDir::tempPath();   // (each user's own)
#else
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    return runtime.isEmpty() ? QDir::tempPath() : runtime;
#endif
}

QString WindowInstance::lockPath(const QString &resultsRoot) const {
    const QByteArray of = SameFolder(resultsRoot).toUtf8();
    const QString name = QString::fromLatin1(QCryptographicHash::hash(of, QCryptographicHash::Sha256).toHex().left(16));
    return QDir(folder_).filePath(QStringLiteral("forevertas-%1.lock").arg(name));
}

QString WindowInstance::SocketName(const QString &lockPath) {
#if defined(Q_OS_WIN)
    return QFileInfo(lockPath).completeBaseName();
#else
    return lockPath.chopped(5) + QStringLiteral(".sock");
#endif
}

WindowInstance::Answer WindowInstance::Ask(const QString &socketName, qint64 pid) {
    QLocalSocket socket;
    socket.connectToServer(socketName);
    if (!socket.waitForConnected(500)) return Answer::None;
#if defined(Q_OS_WIN)
    // (Windows lets only the app in front bring another one there)
    AllowSetForegroundWindow(static_cast<DWORD>(pid));
#else
    Q_UNUSED(pid)
#endif
    socket.write(kShow + qgetenv("XDG_ACTIVATION_TOKEN") + '\n');
    socket.flush();
    while (!socket.canReadLine()) {
        if (!socket.waitForReadyRead(1000)) return Answer::None;
    }
    const QByteArray line = socket.readLine();
    return line == kShown ? Answer::Shown : line == kClosing ? Answer::Closing : Answer::None;
}

WindowInstance::Start WindowInstance::start(const QString &resultsRoot, int answerMs, int closingMs) {
    const QString path = lockPath(resultsRoot);
    auto lock = std::make_unique<QLockFile>(path);
    lock->setStaleLockTime(0);   // (a window open for days still holds it; one that ended does not)
    QElapsedTimer waited;
    waited.start();
    bool closing = false;
    for (;;) {
        if (lock->tryLock(100)) {
            lock_ = std::move(lock);
            listen();
            return Start::Go;
        }
        if (lock->error() != QLockFile::LockFailedError) {
            // (no place for the lock: better a window than none)
            diagnostics::Log("window: no lock can be made in %s", qUtf8Printable(folder_));
            return Start::Go;
        }
        qint64 pid = 0;
        QString host, application;
        lock->getLockInfo(&pid, &host, &application);
        const Answer answer = Ask(SocketName(path), pid);
        if (answer == Answer::Shown) return Start::Shown;
        closing = answer == Answer::Closing || closing;
        if (waited.elapsed() > (closing ? closingMs : answerMs)) return closing ? Start::Closing : Start::NoAnswer;
        QThread::msleep(100);
    }
}

bool WindowInstance::follow(const QString &resultsRoot) {
    const QString path = lockPath(resultsRoot);
    if (lock_ != nullptr && lock_->fileName() == path) return true;
    auto lock = std::make_unique<QLockFile>(path);
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0)) {
        diagnostics::Log("window: another one has the results folder %s", qUtf8Printable(resultsRoot));
        return false;
    }
    server_.reset();
    lock_ = std::move(lock);
    listen();
    return true;
}

void WindowInstance::listen() {
    const QString name = SocketName(lock_->fileName());
    // (the lock is ours: a socket there is what a window that crashed left)
    QLocalServer::removeServer(name);
    server_ = std::make_unique<QLocalServer>();
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    connect(server_.get(), &QLocalServer::newConnection, this, &WindowInstance::answer);
    if (!server_->listen(name))
        diagnostics::Log("window: cannot be asked to show: %s", qUtf8Printable(server_->errorString()));
}

void WindowInstance::answer() {
    while (QLocalSocket *const socket = server_->nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        const auto read = [this, socket] {
            if (!socket->canReadLine()) return;
            const QByteArray line = socket->readLine().chopped(1);
            if (!line.startsWith(kShow)) return;
            const bool closing = closing_ && closing_();
            socket->write(closing ? kClosing : kShown);
            socket->flush();
            if (!closing) emit showRequested(line.mid(static_cast<qsizetype>(qstrlen(kShow))));
        };
        connect(socket, &QLocalSocket::readyRead, this, read);
        read();
    }
}

void BringToFront(QWindow &window, const QByteArray &token) {
    if (!token.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", token);
    if (window.windowStates() & Qt::WindowMinimized)
        window.setWindowStates(window.windowStates() & ~Qt::WindowMinimized);
    // (not show(): that is showNormal(), out of maximized and full screen)
    window.setVisible(true);
    window.raise();
    window.requestActivate();
}

}  // namespace forevertas::app
