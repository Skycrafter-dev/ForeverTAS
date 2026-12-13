#include "viewer/eco_mode.h"

#include "app/app_settings.h"
#include "viewer/render_module_library.h"

#include <QVariant>

#include <cmath>

namespace forevertas::viewer {
namespace {

// Absent: not chosen (automatic).
constexpr char kEcoModeKey[] = "graphics/ecoMode";

bool SmallCard() {
    const std::uint64_t memory = RenderModuleDeviceMemory();
    return memory != 0u && memory < EcoMode::kSmallCardBytes;
}

}  // namespace

EcoMode &EcoMode::Instance() {
    static EcoMode *eco = new EcoMode();
    return *eco;
}

bool EcoMode::on() const {
    return automatic() ? SmallCard() : app::AppSettings::Instance().value(QLatin1String(kEcoModeKey)).toBool();
}

bool EcoMode::automatic() const {
    return !app::AppSettings::Instance().contains(QLatin1String(kEcoModeKey));
}

void EcoMode::setOn(bool on) {
    const bool was = this->on();
    app::AppSettings::Instance().setValue(QLatin1String(kEcoModeKey), on);
    if (was != on) emit changed();
}

QString EcoMode::CardMemoryText() {
    const std::uint64_t memory = RenderModuleDeviceMemory();
    if (memory == 0u) return {};
    // (to the half gigabyte: a "2 GB" card has a little less)
    const double gigabytes = std::round(static_cast<double>(memory) / double(1u << 30u) * 2.0) / 2.0;
    return QStringLiteral("%1 GB").arg(gigabytes, 0, 'g', 3);
}

}  // namespace forevertas::viewer
