// Every test process runs on a private, empty user profile: a test never reads what an earlier run (or
// the real app) left in the user's settings, data, caches or documents, and never writes there.
//
// CMakeLists.txt compiles this file into every executable built from tests/. It runs before main(), so
// before any QCoreApplication, QSettings or QML engine exists. Processes a test starts (a test running
// itself again, the app) inherit the same profile through the environment; the process that made the
// profile deletes it when it exits. Tests built without Qt use neither QSettings nor QStandardPaths and
// get nothing from this file.
#if __has_include(<QSettings>)
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include <QtGlobal>

#include <memory>

namespace {

constexpr char kRootVariable[] = "FOREVERTAS_TEST_PROFILE_ROOT";

class IsolatedProfile {
public:
    IsolatedProfile() {
        QString root = qEnvironmentVariable(kRootVariable);
        if (root.isEmpty() || !QDir(root).exists()) {
            owned_ = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/forevertas-test-profile-XXXXXX"));
            if (!owned_->isValid()) qFatal("test profile: cannot create a private profile folder in %s",
                                           qPrintable(QDir::tempPath()));
            root = owned_->path();
            qputenv(kRootVariable, QFile::encodeName(root));
        }
        const QDir dir(root);
        const auto folder = [&dir](const char *name) {
            const QString path = dir.filePath(QString::fromLatin1(name));
            QDir().mkpath(path);
            return path;
        };
        const auto point = [](const char *variable, const QString &path) {
            qputenv(variable, QFile::encodeName(QDir::toNativeSeparators(path)));
        };
        // Where the app's QStandardPaths and the platform look for the user's folders.
#ifdef Q_OS_WIN
        // Windows resolves AppData, LocalAppData and Documents from these for this process.
        point("USERPROFILE", folder("home"));
        point("APPDATA", folder("home/AppData/Roaming"));
        point("LOCALAPPDATA", folder("home/AppData/Local"));
        folder("home/Documents");
#else
        point("HOME", folder("home"));
        point("XDG_CONFIG_HOME", folder("home/.config"));
        point("XDG_DATA_HOME", folder("home/.local/share"));
        point("XDG_CACHE_HOME", folder("home/.cache"));
        point("XDG_STATE_HOME", folder("home/.local/state"));
        folder("home/Documents");
#endif
        QStandardPaths::setTestModeEnabled(true);
        // The app's settings (QSettings() everywhere): an INI file here, never the registry or ~/.config.
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, folder("settings"));
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, folder("settings-system"));
    }

private:
    std::unique_ptr<QTemporaryDir> owned_;  // set in the process that made the profile
};

const IsolatedProfile profile;

}  // namespace

#endif  // __has_include(<QSettings>)
