#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include <functional>

namespace forevertas::app {

class ShutdownController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool closing READ closing NOTIFY stateChanged)
    Q_PROPERTY(bool delayed READ delayed NOTIFY stateChanged)
public:
    ShutdownController(std::function<void()> begin, std::function<bool()> idle,
                       std::function<void()> persist, std::function<void()> forceExit,
                       int graceMs = 5000, QObject *parent = nullptr);
    bool closing() const { return closing_; }
    bool delayed() const { return delayed_; }
    Q_INVOKABLE bool requestClose();
    // What closing waits for, in words: logged when it takes long.
    void setPendingDescription(std::function<QString()> pending) { pending_ = std::move(pending); }
    Q_INVOKABLE void forceExit();
    // What ends the app in place of closing its window, where closing it can hang (main.cpp: Wayland). Unset
    // elsewhere: the window closes and that ends the app.
    void setFinish(std::function<void()> finish) { finish_ = std::move(finish); }
    // Once ready: true when the app is ending with its window still there (saved again, once, for what changed
    // since the close was asked); false when the window is to close.
    Q_INVOKABLE bool finish();
signals:
    void stateChanged();
    void readyToClose();
private:
    void poll();
    std::function<void()> begin_, persist_, forceExit_;
    std::function<bool()> idle_;
    std::function<void()> finish_;
    std::function<QString()> pending_;
    qint64 loggedAt_ = 0;
    QTimer timer_;
    QElapsedTimer elapsed_;
    int graceMs_;
    bool closing_ = false;
    bool delayed_ = false;
    bool ready_ = false;
    bool forced_ = false;
    bool finished_ = false;
};

}
