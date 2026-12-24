#include <catch2/catch_test_macros.hpp>

#include "libslic3r/FilamentPresetMatch.hpp"
#include "libslic3r/Preset.hpp"

using namespace Slic3r;

static Preset filament(const std::string& name, bool system, const std::string& type, bool compatible = true)
{
    Preset preset(Preset::TYPE_FILAMENT, name);
    preset.is_system     = system;
    preset.is_compatible = compatible;
    preset.config.set_key_value("filament_type", new ConfigOptionStrings{type});
    return preset;
}

TEST_CASE("Synced RFID filament picks the user's preset before Generic", "[FilamentPresetMatch]")
{
    // #1317: tag says "Elegoo PETG Pro"; the only Elegoo system preset is for Elegoo printers.
    const Preset generic  = filament("Generic PETG @U1 0.4 nozzle", true, "PETG");
    const Preset elegoo   = filament("Elegoo PETG PRO", true, "PETG", false);
    const Preset user     = filament("Elegoo PETG Pro @U1", false, "PETG");
    const std::vector<const Preset*> list{&generic, &elegoo, &user};

    const Preset* matched = match_filament_preset_by_name(list, "Elegoo PETG Pro", "PETG");
    REQUIRE(matched != nullptr);
    CHECK(matched->name == "Elegoo PETG Pro @U1");
}

TEST_CASE("System preset wins and Generic stays exact", "[FilamentPresetMatch]")
{
    const Preset system_pla = filament("Snapmaker PLA @U1 0.4 nozzle", true, "PLA");
    const Preset user_pla   = filament("Snapmaker PLA", false, "PLA");
    const Preset pa_cf      = filament("Generic PA-CF @U1 0.4 nozzle", true, "PA-CF");
    const Preset pa         = filament("Generic PA @U1 0.4 nozzle", true, "PA");
    const std::vector<const Preset*> list{&user_pla, &system_pla, &pa_cf, &pa};

    CHECK(match_filament_preset_by_name(list, "Snapmaker PLA", "PLA") == &system_pla);
    CHECK(match_filament_preset_by_name(list, "Acme PA", "PA") == &pa);
    CHECK(match_filament_preset_by_name(list, "Acme ASA", "ASA") == nullptr);
    CHECK(match_filament_preset_by_name(list, "", "PA") == nullptr);
}
