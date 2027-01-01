#include "app/appimage_replace.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>

#if defined(Q_OS_LINUX)
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include <cstdio>

namespace forevertas::app {
namespace {

bool Rename(const QString &from, const QString &to) {
    return std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
}

QString BackupOf(const QString &installed) { return installed + QStringLiteral(".previous"); }

}  // namespace

bool ExchangeFilesNow(const QString &first, const QString &second) {
#if defined(Q_OS_LINUX)
    return syscall(SYS_renameat2, AT_FDCWD, QFile::encodeName(first).constData(),
                   AT_FDCWD, QFile::encodeName(second).constData(), RENAME_EXCHANGE) == 0;
#else
    Q_UNUSED(first)
    Q_UNUSED(second)
    return false;
#endif
}

AppImageReplacement ReplaceAppImage(const QString &downloaded, const QString &installed,
                                    const ExchangeFiles &exchange) {
    const QString backup = BackupOf(installed);
    const auto clearBackup = [&backup] { return !QFileInfo::exists(backup) || QFile::remove(backup); };
    if (exchange(installed, downloaded)) {
        if (clearBackup() && Rename(downloaded, backup)) return AppImageReplacement::Done;
        exchange(installed, downloaded);
        return AppImageReplacement::BackupBlocked;
    }
    if (!clearBackup()) return AppImageReplacement::BackupBlocked;
    if (!Rename(installed, backup)) return AppImageReplacement::NotReplaced;
    if (Rename(downloaded, installed)) return AppImageReplacement::Done;
    Rename(backup, installed);
    return AppImageReplacement::NotReplaced;
}

bool PutBackAppImage(const QString &downloaded, const QString &installed, const ExchangeFiles &exchange) {
    const QString backup = BackupOf(installed);
    if (!QFileInfo(backup).isFile()) return false;
    if (exchange(installed, backup)) return Rename(backup, downloaded);
    if (!Rename(installed, downloaded)) return false;
    if (Rename(backup, installed)) return true;
    Rename(downloaded, installed);
    return false;
}

QString UpdateFailedMessage(const QStringList &arguments) {
    const qsizetype at = arguments.indexOf(QLatin1String(kUpdateFailedArgument));
    if (at < 0) return {};
    const QString reason = arguments.value(at + 1);
    const QString why = reason == QLatin1String("backup")
            ? QCoreApplication::translate("UpdateController", "The previous version could not be kept beside it.")
            : reason == QLatin1String("start")
            ? QCoreApplication::translate("UpdateController", "The new version could not be started.")
            : QCoreApplication::translate("UpdateController", "The AppImage could not be replaced.");
    return QCoreApplication::translate(
                   "UpdateController",
                   "The update was not installed. %1 This is still ForeverTAS %2.")
            .arg(why, QCoreApplication::applicationVersion());
}

}  // namespace forevertas::app
