#ifndef FOREVERTAS_SEARCHES_LOADED_MAPS_H
#define FOREVERTAS_SEARCHES_LOADED_MAPS_H

#include <forevervalidator/experimental/physics_sandbox.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace forevertas {

// The maps the app has loaded already (the race viewers'): a search on one
// copies it (an optimized CPU simulation at the race's start, with the
// replay's inputs; the copy shares the map's data) instead of loading the
// map again.
using LoadedMapCopier = std::function<std::optional<forevervalidator::experimental::PhysicsSandbox>(
        const std::string &packDirectory, const std::string &replayPath,
        std::optional<std::uint32_t> validationSeed)>;

void SetLoadedMapCopier(LoadedMapCopier copier);
std::optional<forevervalidator::experimental::PhysicsSandbox> CopyLoadedMap(
        const std::string &packDirectory, const std::string &replayPath,
        std::optional<std::uint32_t> validationSeed);

}  // namespace forevertas

#endif
