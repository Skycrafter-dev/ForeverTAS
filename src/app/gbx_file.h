#ifndef FOREVERTAS_APP_GBX_FILE_H
#define FOREVERTAS_APP_GBX_FILE_H

#include <QString>

namespace forevertas::app {

// What a TrackMania (GBX) file holds, from its header, whatever it is named.
enum class GbxFileKind { NotGbx, Replay, Challenge, Other };

GbxFileKind ReadGbxFileKind(const QString &path);

}  // namespace forevertas::app

#endif
