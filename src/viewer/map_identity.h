#ifndef FOREVERTAS_VIEWER_MAP_IDENTITY_H
#define FOREVERTAS_VIEWER_MAP_IDENTITY_H

#include <QString>

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/validation.h>

namespace forevertas::viewer {

// The key the app files a map under (its TASes, History, drawings): a hash of
// everything the race reads from it: the collision triangles and their
// surfaces, the checkpoint and finish triggers, the car's shapes and the
// race rules (environments, car, play mode, laps, stunts time limit). Two
// maps with the same key run any inputs the same; the map's name, author
// and UID are not part of it.
QString MapKey(const forevervalidator::experimental::PhysicsSandboxSceneView &scene);

// The key the views keep a loaded map under: MapKey, and what only shows (the
// map's UID, mood, every block): the same race with another look is another
// picture, another replay of the same map is the same one. file: the
// Replay.Gbx or Challenge.Gbx it was read from.
QString MapLookKey(const QString &mapKey, forevervalidator::ByteView file);

// The key ForeverTAS 0.3 filed a map under (a hash of its collision
// triangles' positions only), for the map whose MapKey is `mapKey`, once
// MapKey has read that map in this run; "" otherwise. History saved by 0.3
// and its drawings are found by it.
QString LegacyMapKey(const QString &mapKey);

}  // namespace forevertas::viewer

#endif
