#ifndef FOREVERTAS_VIEWER_VIDEO_EXPORT_PROCESS_H
#define FOREVERTAS_VIEWER_VIDEO_EXPORT_PROCESS_H

#include <QJsonObject>
#include <QString>

namespace forevertas::viewer {

// The video export runs in a process of its own (ForeverTAS --export-video
// FOLDER), so a crash in the render module or the graphics driver, while it
// renders or while it closes, cannot close the app. The app and the exporter
// talk through files in FOLDER:
//   request.json  what to render (written by the app)
//   status.json   {"log", "done", "count", "returned", "error"} (written by
//                 the exporter: its log, frames done of frames, and once the
//                 module returned, 1 or 0 and the module's error)
//   stop          made by the app to stop the export
inline constexpr char kVideoExportArgument[] = "--export-video";

// The exporter's side: renders request.json's video, keeps status.json up to
// date. Needs a QGuiApplication. Returns the process's exit code.
int RunVideoExport(const QString &folder);

// Whether the file is a whole MP4: its top-level boxes fill it exactly and
// include the movie header (moov) and the media (mdat).
bool Mp4Complete(const QString &path);

}  // namespace forevertas::viewer

#endif
