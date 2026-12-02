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
        std::optional<std::uint32_t> validationSeed) {
    LoadedMapCopier copier;
    {
        Registry &registry = TheRegistry();
        const std::lock_guard<std::mutex> hold(registry.lock);
        copier = registry.copier;
    }
    if (!copier) return std::nullopt;
    try {
        return copier(packDirectory, replayPath, validationSeed);
    } catch (...) {
        return std::nullopt;
    }
}

}  // namespace forevertas
