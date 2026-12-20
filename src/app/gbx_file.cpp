#include "app/gbx_file.h"

#include "mutations/input_event_formatter.h"

#include <QFileInfo>

#include <QFile>

#include <array>
#include <cstdint>

namespace forevertas::app {

GbxFileKind ReadGbxFileKind(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return GbxFileKind::NotGbx;
    // "GBX", the version (16 bits), its format letters (binary or text,
    // compression of the references and of the body, and from version 4
    // the references' kind), then the main class (32 bits, little-endian).
    std::array<char, 13> header{};
    const qint64 read = file.read(header.data(), header.size());
    if (read < 9 || header[0] != 'G' || header[1] != 'B' || header[2] != 'X') return GbxFileKind::NotGbx;
    const auto version = static_cast<unsigned>(static_cast<unsigned char>(header[3]) |
                                               static_cast<unsigned char>(header[4]) << 8u);
    const int classAt = version >= 4u ? 9 : version == 3u ? 8 : -1;
    if (classAt < 0 || read < classAt + 4) return GbxFileKind::Other;
    std::uint32_t classId = 0u;
    for (int byte = 3; byte >= 0; --byte) classId = classId << 8u | static_cast<unsigned char>(header[classAt + byte]);
    // Mirror the pinned Validator's IsReplayClassId and WrapClassId.
    // Otherwise an older replay loads a valid map but silently loses the
    // input script (and drag/drop rejects the very same file).
    if (classId == 0x03093000u || classId == 0x2407e000u || classId == 0x2403f000u)
        return GbxFileKind::Replay;
    if (classId == 0x03043000u) return GbxFileKind::Challenge;
    return GbxFileKind::Other;
}

QString InputScriptFileMessage(const QString &path) {
    if (ReadGbxFileKind(path) != GbxFileKind::NotGbx) return {};
    QFile file(path);
    // an input script of a long run is well under a megabyte
    if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > 4 * 1024 * 1024) return {};
    const QByteArray bytes = file.readAll();
    const auto parsed = ParseInputScript(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
    if (!parsed || parsed.commands.empty()) return {};
    return QStringLiteral("%1 is an input script, not a replay or a map. Open its map or replay first, then paste "
                          "the script into Inputs > Base input script.").arg(QFileInfo(path).fileName());
}

}  // namespace forevertas::app
