#include "app/file_writer.h"

#include "diagnostics/diagnostics_log.h"

#include <QDir>
#include <QFileInfo>
#include <QSaveFile>

namespace forevertas::app {

FileWriter &FileWriter::Instance() {
    static FileWriter writer;
    return writer;
}

FileWriter::~FileWriter() { shutDown(); }

bool FileWriter::WriteNow(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

void FileWriter::write(const QString &path, QByteArray bytes, const QString &what) {
    run([path, bytes = std::move(bytes), what] {
        if (!WriteNow(path, bytes)) diagnostics::Log("%s: cannot be saved in %s", qUtf8Printable(what), qUtf8Printable(path));
    });
}

void FileWriter::run(std::function<void()> job) {
    std::unique_lock lock(mutex_);
    if (stopped_) {
        lock.unlock();
        job();
        return;
    }
    jobs_.push_back(std::move(job));
    ++asked_;
    if (!thread_.joinable()) {
        thread_ = std::thread([this] {
            std::unique_lock lock(mutex_);
            for (;;) {
                wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
                if (jobs_.empty()) break;   // stopping, nothing left
                std::function<void()> next = std::move(jobs_.front());
                jobs_.pop_front();
                lock.unlock();
                next();
                lock.lock();
                ++finished_;
                done_.notify_all();
            }
        });
    }
    wake_.notify_one();
}

void FileWriter::flush() {
    std::unique_lock lock(mutex_);
    const std::uint64_t target = asked_;
    done_.wait(lock, [&] { return finished_ >= target || stopped_; });
}

void FileWriter::shutDown() {
    std::unique_lock lock(mutex_);
    if (stopped_) return;
    stopping_ = true;
    wake_.notify_one();
    lock.unlock();
    if (thread_.joinable()) thread_.join();
    lock.lock();
    stopped_ = true;
    done_.notify_all();
}

}  // namespace forevertas::app
