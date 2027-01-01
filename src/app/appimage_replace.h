#pragma once

#include <QString>
#include <QStringList>

#include <functional>

namespace forevertas::app {

// An update of the AppImage takes the installed one's place, which stays
// beside it as "<installed>.previous". On any failure the files are as they
// were.
enum class AppImageReplacement { Done, NotReplaced, BackupBlocked };

// Two files' names swapped at once. Not every file system can (network
// folders, some USB drives): the files are then renamed one after the other.
using ExchangeFiles = std::function<bool(const QString &, const QString &)>;
bool ExchangeFilesNow(const QString &first, const QString &second);

AppImageReplacement ReplaceAppImage(const QString &downloaded, const QString &installed,
                                    const ExchangeFiles &exchange = ExchangeFilesNow);
// After a replacement whose new version cannot start: the previous one back.
bool PutBackAppImage(const QString &downloaded, const QString &installed,
                     const ExchangeFiles &exchange = ExchangeFilesNow);

// What the version started again after a failed update tells (its
// "--update-failed <reason>" argument).
inline constexpr char kUpdateFailedArgument[] = "--update-failed";
QString UpdateFailedMessage(const QStringList &arguments);

}  // namespace forevertas::app
