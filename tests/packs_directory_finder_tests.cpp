#include "app/packs_directory_finder.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>

namespace {
void Check(bool okay, const char *why) {
    if (!okay) throw std::runtime_error(why);
}
void Touch(const QString &path) {
    Check(QDir().mkpath(QFileInfo(path).absolutePath()), "could not create fixture directory");
    QFile output(path);
    Check(output.open(QIODevice::WriteOnly) && output.write("fixture") == 7, "could not create fixture file");
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    using namespace forevertas::app;
    try {
        QTemporaryDir root;
        Check(root.isValid(), "could not create isolated install roots");
        // On the reporter's second drive, Steam's directory is "TrackMania United",
        // even though the game is United Forever after Steam's update.
        const auto library = root.filePath(QStringLiteral("secondary drive/SteamLibrary"));
        const QDir steam(library);
        const auto expected = steam.filePath(QStringLiteral("steamapps/common/TrackMania United/Packs"));
        const auto unrelated = steam.filePath(QStringLiteral("steamapps/common/Unrelated/Packs"));
        Touch(QDir(unrelated).filePath(QStringLiteral("packlist.dat")));
        Touch(steam.filePath(QStringLiteral(
                "steamapps/common/TrackMania United/gamedata/Tracks/Campaigns/Nations/Blanc/A12-Speed.Replay.Gbx")));
        const auto patterns = SteamLibraryPacksDirectorySearchPatterns(library);
        Check(FindInstalledPacksDirectory(patterns).isEmpty(),
              "a Replay.Gbx or unrelated app was mistaken for a usable Packs folder");
        Touch(QDir(expected).filePath(QStringLiteral("packlist.dat")));
        Check(FindInstalledPacksDirectory(patterns) == QFileInfo(expected).canonicalFilePath(),
              "the reported steamapps/common/TrackMania United/Packs directory was not discovered");
        const auto old = steam.filePath(QStringLiteral("steamapps/common/TrackMania United Forever/Packs"));
        Touch(QDir(old).filePath(QStringLiteral("packlist.dat")));
        Check(FindInstalledPacksDirectory(patterns) == QFileInfo(old).canonicalFilePath(),
              "the new fallback unexpectedly displaced the previously supported Steam installation");
        const auto explicitInstall = root.filePath(QStringLiteral("retail/Other Install/Packs"));
        Touch(QDir(explicitInstall).filePath(QStringLiteral("packlist.dat")));
        auto explicitOrder = patterns;
        explicitOrder.prepend(explicitInstall);
        Check(FindInstalledPacksDirectory(explicitOrder) == QFileInfo(explicitInstall).canonicalFilePath(),
              "a preceding known root lost its caller-specified precedence");
        Check(SteamLibraryPacksDirectorySearchPatterns(QString()).isEmpty(), "empty Steam root used ambient paths");
        std::cout << "Steam packs: reported United path found; legacy install precedence, explicit root and invalid folders verified\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
