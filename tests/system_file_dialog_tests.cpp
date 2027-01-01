// Open, Browse and Save on a desktop without a file dialog of its own (no
// portal): the app's own dialog, never nothing.

#include "app/system_file_dialog.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <functional>

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// Does something with the dialog once it shows; says whether one did.
template<typename Open>
QString With(Open open, bool &shown, const std::function<void(QFileDialog &)> &act) {
    shown = false;
    QTimer look;
    QObject::connect(&look, &QTimer::timeout, [&] {
        auto *const dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (dialog == nullptr || shown) return;
        shown = true;
        act(*dialog);
    });
    look.start(20);
    return open();
}

}  // namespace

int main(int argc, char **argv) {
    // no session bus: no portal
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/forevertas-test-bus");
    QApplication application(argc, argv);
    using namespace forevertas::app;
    QTemporaryDir folder;
    const QString file = folder.filePath(QStringLiteral("race.Replay.Gbx"));
    QFile replay(file);
    Check(replay.open(QIODevice::WriteOnly), "the fixture's file");
    replay.close();
    bool shown = false;
    const auto accept = [](QFileDialog &dialog) { static_cast<QDialog &>(dialog).done(QDialog::Accepted); };
    Check(With([&] { return OpenSystemFileDialog(QStringLiteral("Open"), file); }, shown, accept) == file && shown,
          "Open shows a dialog, on the file given");
    Check(With([&] { return OpenSystemFileDialog(QStringLiteral("Open"), file); }, shown,
               [](QFileDialog &dialog) { dialog.reject(); }).isEmpty() && shown,
          "cancelled: no file");
    Check(QDir(With([&] { return OpenSystemDirectoryDialog(QStringLiteral("Folder"), folder.path()); }, shown, accept)) ==
                          QDir(folder.path()) && shown,
          "Browse shows a dialog for folders");
    const QString saved = folder.filePath(QStringLiteral("inputs.txt"));
    Check(With([&] { return OpenSystemSaveDialog(QStringLiteral("Save"), saved, QStringLiteral("Inputs"), QStringLiteral("txt")); },
               shown, accept) == saved && shown,
          "Save as shows a dialog, with the name given");
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
