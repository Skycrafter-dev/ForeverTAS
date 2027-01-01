#pragma once

// Optional skin helpers already exported by ForeverViewer. Keep these
// declarations apart from ForeverTAS's frozen API 4 header.
#include "render_module_api.h"

/* Optional (older modules lack them): the car's skin. */
/* Car models, as the profile and skin calls take them. */
#define FTRM_VEHICLE_SNOW_CAR 0
#define FTRM_VEHICLE_DESERT_CAR 1
#define FTRM_VEHICLE_RALLY_CAR 2
#define FTRM_VEHICLE_ISLAND_CAR 3
#define FTRM_VEHICLE_COAST_CAR 4
#define FTRM_VEHICLE_BAY_CAR 5
#define FTRM_VEHICLE_STADIUM_CAR 6
/* The race car's skin from the next frame on, and for maps prepared later:
 * a skin zip by game path ("Skins\\Vehicles\\StadiumCar\\Red.zip", found
 * in the player's folder, GameData or the downloads), a zip file on the
 * local disk, or null or "" for the car's own material. Only the skin's car
 * image (its Diffuse.dds) applies. Returns 1 on success, 0 on failure
 * (*error). */
typedef int (*FtrmSetVehicleSkinFunction)(FtrmModule *module, const char *skin,
                                          char *error, int errorSize);
/* The skin the player's TrackMania profile picks for a car
 * (FTRM_VEHICLE_*), written with a terminating NUL into `buffer`: returns
 * its length (0: the profile picks none), or -1 when it could not be read,
 * the buffer is too small, or no map is prepared. */
typedef int (*FtrmProfileVehicleSkinFunction)(FtrmModule *module, int vehicle,
                                              char *buffer, int bufferSize);
/* The skins installed for a car (FTRM_VEHICLE_*) in GameData, the player's
 * folder and the downloads: `each` gets every skin's game path, in order.
 * Returns how many, or -1 on failure or when no map is prepared. */
typedef int (*FtrmVehicleSkinsFunction)(FtrmModule *module, int vehicle,
                                        void (*each)(void *user, const char *skin),
                                        void *user);
