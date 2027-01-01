#include "searches/loaded_maps.h"

#include <mutex>

namespace forevertas {
namespace {

struct Registry {
    std::mutex lock;
    LoadedMapCopier copier;
};

Registry &TheRegistry() {
    static Registry registry;
    return registry;
}

}  // namespace

void SetLoadedMapCopier(LoadedMapCopier copier) {
    Registry &registry = TheRegistry();
    const std::lock_guard<std::mutex> hold(registry.lock);
    registry.copier = std::move(copier);
}

std::optional<forevervalidator::experimental::PhysicsSandbox> CopyLoadedMap(
        const std::string &packDirectory, const std::string &replayPath,
        std::optional<std::uint32_t> validationSeed, const forevervalidator::AssetBytes &file) {
    LoadedMapCopier copier;
    {
        Registry &registry = TheRegistry();
        const std::lock_guard<std::mutex> hold(registry.lock);
        copier = registry.copier;
    }
    if (!copier) return std::nullopt;
    try {
        std::optional<LoadedMapCopy> copy = copier(packDirectory, replayPath, validationSeed);
        if (!copy || !copy->file || *copy->file != file) return std::nullopt;
        return std::move(copy->sandbox);
    } catch (...) {
        return std::nullopt;
    }
}

}  // namespace forevertas
