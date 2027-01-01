// The GPU modules' folder: which modules are deleted, and which never.
#include "app/compute_modules.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>

namespace {

void Write(const QString &path, const QByteArray &text) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size())
        throw std::runtime_error("cannot write " + path.toStdString());
}

void AddModule(const QDir &root, const QString &name, const char *backend) {
    if (!root.mkpath(name)) throw std::runtime_error("cannot make a folder");
    Write(root.filePath(name + QStringLiteral("/library.dll")), "code");
    if (backend != nullptr)
        Write(root.filePath(name + QStringLiteral("/module.json")), QByteArray("{\"backend\": \"") + backend + "\"}");
}

int failures = 0;

void Check(const QStringList &found, const QStringList &expected, const char *what) {
    if (found == expected) return;
    ++failures;
    std::cerr << "FAILED: " << what << ": " << found.join(QStringLiteral(", ")).toStdString() << '\n';
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    try {
        const QTemporaryDir folder;
        const QDir root(folder.path());
        AddModule(root, QStringLiteral("cuda-new"), "cuda");
        AddModule(root, QStringLiteral("cuda-old"), "cuda");
        AddModule(root, QStringLiteral("cuda-older"), nullptr);       // its libraries were in use when it was deleted
        AddModule(root, QStringLiteral("cuda-stopped.new"), "cuda");  // ForeverTAS ended while it was unpacked
        AddModule(root, QStringLiteral("hip"), "hip");                // no other was ever installed
        Write(root.filePath(QStringLiteral("active-cuda")), "cuda-new\n");
        const QDateTime later = QDateTime::currentDateTime().addSecs(2 * 3600);
        using forevertas::app::LeftoverModuleFolders;
        Check(LeftoverModuleFolders(root, {}, later),
              {QStringLiteral("cuda-old"), QStringLiteral("cuda-older"), QStringLiteral("cuda-stopped.new")},
              "not exactly the unused modules");
        Check(LeftoverModuleFolders(root, {QStringLiteral("cuda-old")}, later),
              {QStringLiteral("cuda-older"), QStringLiteral("cuda-stopped.new")}, "a module in use is deleted");
        Check(LeftoverModuleFolders(root, {}, QDateTime::currentDateTime()), {},
              "a module that may just be being installed is deleted");
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << (failures == 0 ? "compute modules tests passed\n" : "compute modules tests FAILED\n");
    return failures == 0 ? 0 : 1;
}
