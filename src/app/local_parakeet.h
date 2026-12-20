#pragma once
#include "app/local_recognizer.h"
#include <memory>
namespace forevertas::app {
bool HasParakeetFiles(const QString& path);
std::unique_ptr<LocalRecognizer> MakeParakeetRecognizer(std::function<QString()> verifiedLocation = {});
}
