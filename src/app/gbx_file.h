#ifndef FOREVERTAS_APP_GBX_FILE_H
#define FOREVERTAS_APP_GBX_FILE_H

#include <QString>

namespace forevertas::app {

// What a TrackMania (GBX) file holds, from its header, whatever it is named.
enum class GbxFileKind { NotGbx, Replay, Challenge, Other };

GbxFileKind ReadGbxFileKind(const QString &path);

// A text file of inputs ("0.00 press up"...: the Base input script's language), not a replay or a map: what to say
// instead of failing to decode it. Empty when PATH is not such a file.
QString InputScriptFileMessage(const QString &path);

}  // namespace forevertas::app

#endif
