#include "app/compute_archive.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#if defined(FOREVERTAS_TEST_COMPUTE_CHECK_CLEANUP)
#include "forevertas_compute_abi.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#endif

#include <zstd.h>

#include <iostream>

namespace {

// One tar member, as compute_modules.py writes it: header and data padded to 512.
QByteArray TarEntry(const QByteArray &name, const QByteArray &data) {
    QByteArray header(512, '\0');
    header.replace(0, name.size(), name);
    header.replace(100, 7, "0000644");
    header.replace(108, 7, "0000000");
    header.replace(116, 7, "0000000");
    header.replace(124, 11, QByteArray::number(data.size(), 8).rightJustified(11, '0'));
    header.replace(136, 11, "00000000000");
    header[156] = '0';
    header.replace(257, 5, "ustar");
    header.replace(148, 8, "        ");
    unsigned sum = 0;
    for (const char c : header) sum += static_cast<unsigned char>(c);
    header.replace(148, 7, QByteArray::number(sum, 8).rightJustified(6, '0') + '\0');
    return header + data + QByteArray((512 - data.size() % 512) % 512, '\0');
}

QByteArray FinishTar(QByteArray tar) {
    tar.append(QByteArray(1024, '\0'));
    tar.append(QByteArray((10240 - tar.size() % 10240) % 10240, '\0'));
    return tar;
}

bool WriteArchive(const QString &path, const QByteArray &tar) {
    QByteArray packed(static_cast<qsizetype>(ZSTD_compressBound(tar.size())), '\0');
    const std::size_t packedSize = ZSTD_compress(packed.data(), packed.size(), tar.constData(), tar.size(), 3);
    if (ZSTD_isError(packedSize)) return false;
    packed.truncate(static_cast<qsizetype>(packedSize));
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(packed) == packed.size();
}

bool RoundTrip(qsizetype tarSize, const QTemporaryDir &root) {
    // the file's size that gives a tar of exactly tarSize bytes
    const qsizetype fileSize = tarSize - 512 - 1024;
    QByteArray data(fileSize, '\0');
    for (qsizetype i = 0; i < fileSize; ++i) data[i] = static_cast<char>((i * 2654435761u) >> 13);
    const QByteArray tar = FinishTar(TarEntry("module.bin", data));
    if (tar.size() != tarSize) {
        std::cerr << "test tar is " << tar.size() << " bytes, wanted " << tarSize << "\n";
        return false;
    }
    const QString archive = root.filePath(QStringLiteral("%1.tar.zst").arg(tarSize));
    if (!WriteArchive(archive, tar)) return false;
    const QString folder = root.filePath(QStringLiteral("out-%1").arg(tarSize));
    QString error;
    if (!forevertas::app::ExtractComputeArchive(archive, folder, &error)) {
        std::cerr << "tar of " << tarSize << " bytes: " << error.toStdString() << "\n";
        return false;
    }
    QFile unpacked(QDir(folder).filePath(QStringLiteral("module.bin")));
    if (!unpacked.open(QIODevice::ReadOnly) || unpacked.readAll() != data) {
        std::cerr << "tar of " << tarSize << " bytes: wrong contents\n";
        return false;
    }
    return true;
}

// A disk full in a file's last bytes, which are written only when it is closed.
bool FullDisk(const QTemporaryDir &root) {
#if defined(Q_OS_LINUX)
    const QString archive = root.filePath(QStringLiteral("full.tar.zst"));
    const QString folder = root.filePath(QStringLiteral("out-full"));
    if (!WriteArchive(archive, FinishTar(TarEntry("module.bin", QByteArray(100, 'x')))) || !QDir().mkpath(folder) ||
        !QFile::link(QStringLiteral("/dev/full"), QDir(folder).filePath(QStringLiteral("module.bin")))) {
        std::cerr << "the full disk fixture could not be made\n";
        return false;
    }
    QString error;
    if (forevertas::app::ExtractComputeArchive(archive, folder, &error) || !error.contains(QStringLiteral("module.bin"))) {
        std::cerr << "a file that could not be written counts as unpacked\n";
        return false;
    }
#else
    Q_UNUSED(root)
#endif
    return true;
}

#if defined(FOREVERTAS_TEST_COMPUTE_CHECK_CLEANUP)
bool CheckCleanup(const QString &app, const QString &fixture, const QTemporaryDir &root) {
    const QString name = QFileInfo(fixture).fileName();
    QFile image(fixture);
    if (!image.open(QIODevice::ReadOnly)) return false;
    const auto manifest = QJsonDocument(QJsonObject{
        {QStringLiteral("id"), QStringLiteral("cleanup-fixture")},
        {QStringLiteral("backend"), QStringLiteral("cuda")},
        {QStringLiteral("abi"), QString::fromLatin1(forevertas::kComputeAbi)},
        {QStringLiteral("file"), name}
    }).toJson();
    const QString archive = root.filePath(QStringLiteral("fixture.tar.zst"));
    const QString temp = root.filePath(QStringLiteral("temp"));
    if (!QDir().mkdir(temp) || !WriteArchive(archive, FinishTar(
            TarEntry("module.json", manifest) + TarEntry(name.toUtf8(), image.readAll())))) return false;

    bool okay = true;
    for (const int expected : {0, 3, 1}) {
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("TMPDIR"), temp);
        environment.insert(QStringLiteral("XDG_DATA_HOME"), root.filePath(QStringLiteral("data")));
        environment.remove(QStringLiteral("FOREVERTAS_COMPUTE_DIR"));
        environment.remove(QStringLiteral("FOREVERTAS_TEST_REJECT_COMPUTE_MODULE"));
        if (expected == 1) {
            environment.insert(QStringLiteral("FOREVERTAS_TEST_REJECT_COMPUTE_MODULE"), QStringLiteral("1"));
        }
        QStringList args{QStringLiteral("--check-compute-module"), archive};
        if (expected == 3) args << QStringLiteral("unused-packs") << QStringLiteral("unused-replay");
        QProcess child;
        child.setProcessEnvironment(environment);
        child.start(app, args);
        if (!child.waitForFinished(10000)) {
            child.kill();
            child.waitForFinished();
            std::cerr << "compute checker did not finish: " << child.errorString().toStdString() << '\n';
            return false;
        }
        const QByteArray out = child.readAllStandardOutput();
        const QByteArray err = child.readAllStandardError();
        const bool cleaned = QDir(temp).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).empty();
        if (child.exitStatus() != QProcess::NormalExit || child.exitCode() != expected || !cleaned ||
            !err.contains("fixture unloaded before removal") ||
            (expected != 1 && !out.contains("cleanup-fixture: loaded"))) {
            std::cerr << "compute check exit " << expected << ": " << child.exitCode()
                      << ", temp empty " << cleaned << ", output: " << out.constData() << err.constData() << '\n';
            okay = false;
        }
    }
    return okay;
}
#endif

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir root;
#if defined(FOREVERTAS_TEST_COMPUTE_CHECK_CLEANUP)
    if (argc == 3) {
        const bool okay = root.isValid() && CheckCleanup(
                QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]), root);
        std::cout << (okay ? "compute check cleanup passed\n" : "compute check cleanup FAILED\n");
        return okay ? 0 : 1;
    }
#endif
    const auto block = static_cast<qsizetype>(ZSTD_DStreamOutSize());
    bool okay = true;
    // decompressed sizes that end exactly at the end of zstd's output buffer (a real module can be
    // 110 of them; a tar is whole 10240-byte records), and ones that do not
    for (const qsizetype tarSize : {5 * block, 110 * block, 5 * block + 10240, qsizetype{20480}})
        okay = RoundTrip(tarSize, root) && okay;
    okay = FullDisk(root) && okay;
    std::cout << (okay ? "compute archive tests passed\n" : "compute archive tests FAILED\n");
    return okay ? 0 : 1;
}
