#ifndef FOREVERTAS_SEARCHES_LOADED_MAPS_H
#define FOREVERTAS_SEARCHES_LOADED_MAPS_H

#include <forevervalidator/experimental/physics_sandbox.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace forevertas {

// The maps the app has loaded already (the race viewers'): a search on one
// copies it (an optimized CPU simulation at the race's start, with the
// replay's inputs; the copy shares the map's data) instead of loading the
// map again. With the file's bytes it was loaded from.
struct LoadedMapCopy {
    forevervalidator::experimental::PhysicsSandbox sandbox;
    std::shared_ptr<const forevervalidator::AssetBytes> file;
};
using LoadedMapCopier = std::function<std::optional<LoadedMapCopy>(
        const std::string &packDirectory, const std::string &replayPath,
        std::optional<std::uint32_t> validationSeed)>;

void SetLoadedMapCopier(LoadedMapCopier copier);
// None when the loaded map is not of `file`, the replay's bytes now (it was
// saved again since the race view loaded it).
std::optional<forevervalidator::experimental::PhysicsSandbox> CopyLoadedMap(
        const std::string &packDirectory, const std::string &replayPath,
        std::optional<std::uint32_t> validationSeed, const forevervalidator::AssetBytes &file);

}  // namespace forevertas

#endif
