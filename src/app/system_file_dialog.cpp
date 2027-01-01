#include "app/system_file_dialog.h"

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QWindow>

#if defined(Q_OS_LINUX)
#include "diagnostics/diagnostics_log.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QEventLoop>
#include <QFileDialog>
#include <QUrl>
#include <QVariantMap>

#include <atomic>
#include <optional>

#if __has_include(<QtGui/private/qdesktopunixservices_p.h>)
#include <QtGui/private/qdesktopunixservices_p.h>
#include <QtGui/private/qguiapplication_p.h>
#include <QtGui/qpa/qplatformintegration.h>
#define FOREVERTAS_PORTAL_WINDOW_IDENTIFIER 1
#endif

namespace forevertas::app {
namespace {

constexpr char kPortalService[] = "org.freedesktop.portal.Desktop";
constexpr char kPortalPath[] = "/org/freedesktop/portal/desktop";
constexpr char kFileChooserInterface[] =
        "org.freedesktop.portal.FileChooser";
constexpr char kRequestInterface[] = "org.freedesktop.portal.Request";

class PortalResponse final : public QObject {
    Q_OBJECT

public:
    QString selectedPath;
    bool answered = false;   // (it can come before anything waits for it)
    QEventLoop loop;

public slots:
    void HandleResponse(uint response, const QVariantMap &results) {
        answered = true;
        if (response == 0u) {
            const QStringList uris =
                    results.value(QStringLiteral("uris")).toStringList();
            if (!uris.isEmpty()) {
                selectedPath = QUrl(uris.front()).toLocalFile();
            }
        }
        loop.quit();
    }
};

// The window the dialog belongs to, so the desktop shows it over that window
// (on Wayland, a handle exported for it; on X11, its id).
QString PortalParentWindow() {
    QWindow *window = QGuiApplication::focusWindow();
    if (window == nullptr && !QGuiApplication::topLevelWindows().isEmpty()) {
        window = QGuiApplication::topLevelWindows().front();
    }
    if (window == nullptr) return {};
#if defined(FOREVERTAS_PORTAL_WINDOW_IDENTIFIER)
    if (auto *services = dynamic_cast<QDesktopUnixServices *>(
                QGuiApplicationPrivate::platformIntegration()->services())) {
        return services->portalWindowIdentifier(window);
    }
#endif
    if (QGuiApplication::platformName() != QStringLiteral("xcb")) return {};
    return QStringLiteral("x11:%1").arg(
            static_cast<qulonglong>(window->winId()), 0, 16);
}

QByteArray PortalPathBytes(const QString &path) {
    QByteArray bytes = QDir::toNativeSeparators(path).toUtf8();
    bytes.append('\0');
    return bytes;
}

enum class PortalDialogKind { OpenFile, OpenDirectory, SaveFile };

// The desktop's dialog; empty when cancelled, none when the desktop has no
// file dialog to offer (no session bus, no portal, one that fails).
std::optional<QString> OpenPortalDialog(const QString &title,
                                        const QString &initialPath,
                                        PortalDialogKind kind) {
    const bool directory = kind == PortalDialogKind::OpenDirectory;
    const bool save = kind == PortalDialogKind::SaveFile;
    QDBusConnection connection = QDBusConnection::sessionBus();
    if (!connection.isConnected()) {
        diagnostics::Log("file dialog: no session bus");
        return std::nullopt;
    }

    static std::atomic_uint64_t sequence{0u};
    const QString token = QStringLiteral("forevertas_%1_%2")
                                  .arg(QCoreApplication::applicationPid())
                                  .arg(sequence.fetch_add(1u));
    QString sender = connection.baseService();
    sender.remove(0, sender.startsWith(QLatin1Char(':')) ? 1 : 0);
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    const QString requestPath =
            QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2")
                    .arg(sender, token);

    PortalResponse response;
    if (!connection.connect(
                kPortalService,
                requestPath,
                kRequestInterface,
                QStringLiteral("Response"),
                &response,
                SLOT(HandleResponse(uint,QVariantMap)))) {
        diagnostics::Log("file dialog: the desktop's cannot be listened to");
        return std::nullopt;
    }

    const QFileInfo initial(initialPath);
    const QString initialDirectory = directory
            ? initialPath
            : (initial.isDir() ? initial.absoluteFilePath()
                               : initial.absolutePath());
    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), token);
    options.insert(QStringLiteral("modal"), true);
    if (save) {
        if (!initial.isDir() && !initial.fileName().isEmpty()) {
            options.insert(QStringLiteral("current_name"), initial.fileName());
        }
    } else {
        options.insert(QStringLiteral("multiple"), false);
        options.insert(QStringLiteral("directory"), directory);
    }
    if (!initialDirectory.isEmpty()) {
        options.insert(QStringLiteral("current_folder"),
                       PortalPathBytes(initialDirectory));
    }

    QDBusMessage message = QDBusMessage::createMethodCall(
            kPortalService,
            kPortalPath,
            kFileChooserInterface,
            save ? QStringLiteral("SaveFile") : QStringLiteral("OpenFile"));
    message << PortalParentWindow() << title << options;
    // (the window goes on meanwhile: a portal that does not answer takes 25 s to fail)
    QDBusPendingCallWatcher pending(connection.asyncCall(message));
    if (!pending.isFinished()) {
        QEventLoop waiting;
        QObject::connect(&pending, &QDBusPendingCallWatcher::finished, &waiting, &QEventLoop::quit);
        waiting.exec();
    }
    const QDBusPendingReply<QDBusObjectPath> reply = pending;
    if (reply.isError()) {
        diagnostics::Log("file dialog: the desktop has none (%s: %s)", qUtf8Printable(reply.error().name()),
                         qUtf8Printable(reply.error().message()));
        connection.disconnect(
                kPortalService,
                requestPath,
                kRequestInterface,
                QStringLiteral("Response"),
                &response,
                SLOT(HandleResponse(uint,QVariantMap)));
        return std::nullopt;
    }

    const QString returnedPath = reply.value().path();
    if (returnedPath != requestPath) {
        connection.disconnect(
                kPortalService,
                requestPath,
                kRequestInterface,
                QStringLiteral("Response"),
                &response,
                SLOT(HandleResponse(uint,QVariantMap)));
        if (!connection.connect(
                    kPortalService,
                    returnedPath,
                    kRequestInterface,
                    QStringLiteral("Response"),
                    &response,
                    SLOT(HandleResponse(uint,QVariantMap)))) {
            return std::nullopt;
        }
    }

    // (the desktop's service gone with its dialog: no answer will come)
    QDBusServiceWatcher service(kPortalService, connection, QDBusServiceWatcher::WatchForUnregistration);
    QObject::connect(&service, &QDBusServiceWatcher::serviceUnregistered, &response.loop, &QEventLoop::quit);
    if (!response.answered) response.loop.exec();
    connection.disconnect(
            kPortalService,
            returnedPath,
            kRequestInterface,
            QStringLiteral("Response"),
            &response,
            SLOT(HandleResponse(uint,QVariantMap)));
    return response.selectedPath;
}

// Qt's own dialog, for a desktop without one.
QString OpenOwnDialog(const QString &title, const QString &initialPath, PortalDialogKind kind,
                      const QString &filterName = {}, const QString &extension = {}) {
    if (qobject_cast<QApplication *>(QCoreApplication::instance()) == nullptr) return {};
    QFileDialog dialog(nullptr, title);
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    dialog.setFileMode(kind == PortalDialogKind::OpenDirectory ? QFileDialog::Directory
                       : kind == PortalDialogKind::SaveFile    ? QFileDialog::AnyFile
                                                               : QFileDialog::ExistingFile);
    if (kind == PortalDialogKind::OpenDirectory) dialog.setOption(QFileDialog::ShowDirsOnly);
    if (kind == PortalDialogKind::SaveFile) {
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        if (!extension.isEmpty()) {
            dialog.setNameFilter(QStringLiteral("%1 (*.%2)").arg(filterName, extension));
            dialog.setDefaultSuffix(extension);
        }
    }
    const QFileInfo initial(initialPath);
    if (!initialPath.isEmpty()) {
        dialog.setDirectory(kind == PortalDialogKind::OpenDirectory || initial.isDir() ? initial.absoluteFilePath()
                                                                                       : initial.absolutePath());
        if (kind != PortalDialogKind::OpenDirectory && !initial.isDir()) dialog.selectFile(initial.fileName());
    }
    // over the window it belongs to
    dialog.winId();
    if (dialog.windowHandle() != nullptr) dialog.windowHandle()->setTransientParent(QGuiApplication::focusWindow());
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) return {};
    return dialog.selectedFiles().constFirst();
}

}  // namespace

SystemFileDialogBackend ActiveSystemFileDialogBackend() {
    return SystemFileDialogBackend::XdgDesktopPortal;
}

QString OpenSystemDirectoryDialog(const QString &title,
                                  const QString &initialDirectory) {
    const std::optional<QString> chosen = OpenPortalDialog(title, initialDirectory, PortalDialogKind::OpenDirectory);
    return chosen ? *chosen : OpenOwnDialog(title, initialDirectory, PortalDialogKind::OpenDirectory);
}

QString OpenSystemFileDialog(const QString &title,
                             const QString &initialPath) {
    const std::optional<QString> chosen = OpenPortalDialog(title, initialPath, PortalDialogKind::OpenFile);
    return chosen ? *chosen : OpenOwnDialog(title, initialPath, PortalDialogKind::OpenFile);
}

QString OpenSystemSaveDialog(const QString &title,
                             const QString &initialPath,
                             const QString &filterName,
                             const QString &extension) {
    const std::optional<QString> chosen = OpenPortalDialog(title, initialPath, PortalDialogKind::SaveFile);
    return chosen ? *chosen : OpenOwnDialog(title, initialPath, PortalDialogKind::SaveFile, filterName, extension);
}

}  // namespace forevertas::app

#include "system_file_dialog.moc"

#elif defined(Q_OS_WIN)
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace forevertas::app {
namespace {

// The window the dialog belongs to: it shows over it, and the window takes no input meanwhile.
HWND DialogOwner() {
    QWindow *window = QGuiApplication::focusWindow();
    if (window == nullptr && !QGuiApplication::topLevelWindows().isEmpty()) {
        window = QGuiApplication::topLevelWindows().front();
    }
    return window != nullptr ? reinterpret_cast<HWND>(window->winId()) : nullptr;
}

QString OpenWindowsDialog(const QString &title,
                          const QString &initialPath,
                          bool directory) {
    const HRESULT initialized = CoInitializeEx(
            nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool uninitialize = SUCCEEDED(initialized);

    IFileOpenDialog *dialog = nullptr;
    HRESULT result = CoCreateInstance(
            CLSID_FileOpenDialog,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&dialog));
    if (FAILED(result)) {
        if (uninitialize) CoUninitialize();
        return {};
    }
    dialog->SetTitle(
            reinterpret_cast<const wchar_t *>(title.utf16()));

    FILEOPENDIALOGOPTIONS options = 0;
    result = dialog->GetOptions(&options);
    if (SUCCEEDED(result)) {
        options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
        options |= directory ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST;
        result = dialog->SetOptions(options);
    }

    const QFileInfo initial(initialPath);
    const QString initialDirectory = directory
            ? initialPath
            : (initial.isDir() ? initial.absoluteFilePath()
                               : initial.absolutePath());
    if (SUCCEEDED(result) && !initialDirectory.isEmpty()) {
        IShellItem *folder = nullptr;
        result = SHCreateItemFromParsingName(
                reinterpret_cast<const wchar_t *>(
                        initialDirectory.utf16()),
                nullptr,
                IID_PPV_ARGS(&folder));
        if (SUCCEEDED(result)) {
            dialog->SetFolder(folder);
            folder->Release();
        }
        result = S_OK;
    }

    QString selected;
    if (SUCCEEDED(result) && SUCCEEDED(dialog->Show(DialogOwner()))) {
        IShellItem *item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                selected = QString::fromWCharArray(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }

    dialog->Release();
    if (uninitialize) CoUninitialize();
    return selected;
}

QString SaveWindowsDialog(const QString &title,
                          const QString &initialPath,
                          const QString &filterName,
                          const QString &extension) {
    const HRESULT initialized = CoInitializeEx(
            nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool uninitialize = SUCCEEDED(initialized);

    IFileSaveDialog *dialog = nullptr;
    HRESULT result = CoCreateInstance(
            CLSID_FileSaveDialog,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&dialog));
    if (FAILED(result)) {
        if (uninitialize) CoUninitialize();
        return {};
    }
    dialog->SetTitle(reinterpret_cast<const wchar_t *>(title.utf16()));
    FILEOPENDIALOGOPTIONS options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM |
                           FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT);
    }
    const QString pattern = QStringLiteral("*.") + extension;
    if (!extension.isEmpty()) {
        const COMDLG_FILTERSPEC filter{
                reinterpret_cast<const wchar_t *>(filterName.utf16()),
                reinterpret_cast<const wchar_t *>(pattern.utf16())};
        dialog->SetFileTypes(1, &filter);
        dialog->SetDefaultExtension(
                reinterpret_cast<const wchar_t *>(extension.utf16()));
    }
    const QFileInfo initial(initialPath);
    const QString folderPath = QDir::toNativeSeparators(initial.absolutePath());
    IShellItem *folder = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(
                reinterpret_cast<const wchar_t *>(folderPath.utf16()),
                nullptr,
                IID_PPV_ARGS(&folder)))) {
        dialog->SetFolder(folder);
        folder->Release();
    }
    if (!initial.fileName().isEmpty()) {
        dialog->SetFileName(
                reinterpret_cast<const wchar_t *>(initial.fileName().utf16()));
    }

    QString selected;
    if (SUCCEEDED(dialog->Show(DialogOwner()))) {
        IShellItem *item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                selected = QString::fromWCharArray(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }

    dialog->Release();
    if (uninitialize) CoUninitialize();
    return selected;
}

}  // namespace

SystemFileDialogBackend ActiveSystemFileDialogBackend() {
    return SystemFileDialogBackend::WindowsIFileDialog;
}

QString OpenSystemSaveDialog(const QString &title,
                             const QString &initialPath,
                             const QString &filterName,
                             const QString &extension) {
    return SaveWindowsDialog(title, initialPath, filterName, extension);
}

QString OpenSystemDirectoryDialog(const QString &title,
                                  const QString &initialDirectory) {
    return OpenWindowsDialog(title, initialDirectory, true);
}

QString OpenSystemFileDialog(const QString &title,
                             const QString &initialPath) {
    return OpenWindowsDialog(title, initialPath, false);
}

}  // namespace forevertas::app

#else
#error ForeverTAS requires a platform-native system file dialog implementation
#endif
