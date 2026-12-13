// Eco mode (viewer/eco_mode.h): automatic until chosen, then as chosen, and
// what Preferences shows of it. (Its effects with a real render module are
// checked by eye: forevertas-ui-capture with FOREVERTAS_RENDER_MODULE.)
#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "viewer/eco_mode.h"
#include "viewer/module_run_preview.h"

#include <QCoreApplication>
#include <QStandardPaths>

#include <iostream>

namespace {

bool Check(bool condition, const char *message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("EcoMode"));
    QStandardPaths::setTestModeEnabled(true);
    forevertas::app::AppSettings::Instance().clear();
    using forevertas::viewer::EcoMode;
    EcoMode &eco = EcoMode::Instance();
    forevertas::app::AppPreferences &preferences = forevertas::app::AppPreferences::Instance();
    int changes = 0;
    QObject::connect(&eco, &EcoMode::changed, [&changes] { ++changes; });
    bool okay = true;

    // No In-game device here: the card's memory is not known, so not small.
    okay &= Check(eco.automatic(), "eco mode chosen before anyone chose it");
    okay &= Check(!eco.on(), "eco mode on by itself without a known small card");
    okay &= Check(EcoMode::CardMemoryText().isEmpty(), "a card's memory without a device");
    okay &= Check(preferences.ecoModeNote().isEmpty(), "a note while eco mode is off");

    preferences.setEcoMode(true);
    okay &= Check(eco.on() && preferences.ecoMode(), "eco mode not on once chosen");
    okay &= Check(!eco.automatic(), "eco mode still automatic once chosen");
    okay &= Check(changes == 1, "turning eco mode on not announced once");
    okay &= Check(preferences.ecoModeNote().isEmpty(), "\"on by itself\" for a choice");
    okay &= Check(!forevertas::viewer::ModuleRunPreview::available(), "cards' In-game pictures in eco mode");

    preferences.setEcoMode(false);
    okay &= Check(!eco.on() && !eco.automatic(), "eco mode not off once chosen off");
    okay &= Check(changes == 2, "turning eco mode off not announced");
    preferences.setEcoMode(false);
    okay &= Check(changes == 2, "the same choice announced again");

    // The choice is kept, and forgetting it makes it automatic again.
    okay &= Check(forevertas::app::AppSettings::Instance().contains(QStringLiteral("graphics/ecoMode")),
                  "the choice not saved");
    forevertas::app::AppSettings::Instance().remove(QStringLiteral("graphics/ecoMode"));
    okay &= Check(eco.automatic() && !eco.on(), "not automatic again once the choice is gone");

    if (okay) std::cout << "eco mode tests passed\n";
    return okay ? 0 : 1;
}
