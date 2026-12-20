#pragma once
#include <QString>
namespace forevertas::app {
// The preview deliberately isolates HOME. The authorization root belongs to
// the OS account, not to Qt's environment-derived preferences directory.
QString SystemVoiceAccountHome();
QString VoiceCaptureAccountHome();
}
