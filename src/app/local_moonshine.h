#pragma once
#include "app/local_recognizer.h"
#include <memory>
namespace forevertas::app {
bool HasMoonshineFiles(const QString& path);
std::unique_ptr<LocalRecognizer> MakeLocalRecognizer();
bool CheckMoonshineModel(const QString& model,QString *problem);
// The packaged runtime pair (Moonshine 0.1.6 + ONNX Runtime 1.23.2) loads and matches; no model needed.
bool CheckMoonshineRuntime(QString *problem);
// A developer's model folder (FOREVERTAS_SPEECH_MODEL), only in builds made with
// FOREVERTAS_VOICE_TEST_BUILD=ON; release builds use the verified first-use cache only.
QString VoiceModelOverride();
}
