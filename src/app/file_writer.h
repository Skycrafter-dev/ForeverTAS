#pragma once

#include <QByteArray>
#include <QString>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace forevertas::app {

// The files the app keeps as it goes (tabs, TASes), written by a thread of
// their own, in the order asked: the window never waits for the disk (a
// complete write waits until the data is on it, which on a busy disk took
// seconds).
class FileWriter final {
public:
    static FileWriter &Instance();
    ~FileWriter();

    // The whole file, atomically (the old one stays until the new one is
    // complete); a failure is logged as what.
    void write(const QString &path, QByteArray bytes, const QString &what);
    // Any other file work, in order with the writes.
    void run(std::function<void()> job);
    // Returns once everything asked before is done.
    void flush();
    // Flushes and ends the thread; later work is done at once by the caller.
    void shutDown();

    static bool WriteNow(const QString &path, const QByteArray &bytes);

private:
    FileWriter() = default;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    std::deque<std::function<void()>> jobs_;
    std::uint64_t asked_ = 0;
    std::uint64_t finished_ = 0;
    bool stopping_ = false;
    bool stopped_ = false;
    std::thread thread_;
};

}  // namespace forevertas::app
