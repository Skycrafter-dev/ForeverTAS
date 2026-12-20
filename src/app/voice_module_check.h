#pragma once

// The one check of a voice module in this app (docs/VOICE_MODULES.md): the host's checks, fv_init
// with this app's capabilities document, and every self-test answer through the app's own answer
// check (CheckVoiceAnswer). The module store, the answering chain and --check-voice-module use it,
// so a module that passes one passes all of them.

#include "app/voice_wasm_host.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <memory>

namespace forevertas::app {

// This app's capabilities document, as a module receives it in fv_init (compact JSON).
QByteArray VoiceCapabilitiesBytes(const QString &appVersion);

// The app's check of a module answer to `request` (CheckVoiceAnswer at the request's own revision).
QString CheckVoiceModuleAnswer(const QJsonObject &response, const QJsonObject &request);

std::unique_ptr<VoiceModule> LoadVoiceModuleForApp(const QByteArray &wasm, const QString &appVersion,
                                                   VoiceModule::LoadResult *result);

// ForeverTAS --check-voice-module MODULE.wasm [REQUESTS.jsonl|-]: loads the module exactly as the
// app does, prints the verdict, then answers each request line (request JSON, or plain text = a
// typed final transcript) with the answer, the app check's verdict, fuel and time.
// Exit 0 = loaded and every answer accepted.
int RunVoiceModuleCheck(const QStringList &arguments, const QString &appVersion);

}  // namespace forevertas::app
