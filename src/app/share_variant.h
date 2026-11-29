#ifndef FOREVERTAS_APP_SHARE_VARIANT_H
#define FOREVERTAS_APP_SHARE_VARIANT_H

// Share codes in the app's Qt shapes: settings as the setup panel keeps them
// (a pass is {id, enabled, settings, chain}), a parsed code as what a
// confirmation shows, and where rebuilt maps are kept.

#include "share/share_code.h"

#include <QString>
#include <QVariantMap>

namespace forevertas::app {

// <app data>/maps: rebuilt maps, <map UID>.Challenge.Gbx.
QString ShareMapsDirectory();

// {"search": {id, settings}, "passes": [{id, enabled, settings, chain?}],
//  "target": {id, settings}, "targetShapeName", "conditionScript",
//  "simulationHorizonMs", "mapKey", "mapName"}: keys only for the parts present; settings
// values are strings, chain is {color, linked}.
QVariantMap ShareSettingsToVariant(const share::ShareSettings &settings);
share::ShareSettings ShareSettingsFromVariant(const QVariantMap &variant);

// {kind: "run"|"settings", ok, error (sentence, empty when ok)} plus, for a
// run, mapName, mapAuthor, environment, mapUid, blockCount, inputCount,
// finished, timeMs, checkpoints; for settings, lines (a string list) and
// settings (ShareSettingsToVariant).
QVariantMap ShareTextPreview(const share::ParsedShareText &parsed);

}  // namespace forevertas::app

#endif
