#include "catch_main.hpp"

#include "slic3r/Utils/SnapmakerFilamentSync.hpp"

#include "libslic3r/Preset.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using namespace Slic3r;

namespace {

// Minimal fixture matching what the A400 screen's PrintHost layer serves for
// GET /printer/objects/query?print_task_config&filament_detect (MoonrakerStatusMapper).
std::string make_query_body(bool slot0_present, bool slot1_present,
                            const std::string& type0 = "ABS", const std::string& type1 = "PLA")
{
    nlohmann::json status = nlohmann::json::object();
    nlohmann::json ptc    = nlohmann::json::object();

    ptc["filament_type"]       = nlohmann::json::array({type0, type1});
    ptc["filament_exist"]      = nlohmann::json::array({slot0_present, slot1_present});
    ptc["filament_sub_type"]   = nlohmann::json::array({"", ""});
    ptc["filament_color_rgba"] = nlohmann::json::array({"FFFFFFFF", "FF0000FF"});
    ptc["filament_vendor"]     = nlohmann::json::array({"Snapmaker", "Snapmaker"});

    status["print_task_config"] = ptc;
    status["filament_detect"]   = nlohmann::json::object();
    status["filament_detect"]["info"] = nlohmann::json::array({
        nlohmann::json::object({{"VENDOR", "Snapmaker"}, {"BED_TEMP", 100}, {"FIRST_LAYER_TEMP", 255}}),
        nlohmann::json::object({{"VENDOR", "NONE"}}),
    });

    nlohmann::json root = nlohmann::json::object();
    root["result"]["status"] = status;
    return root.dump();
}

std::string make_server_info_body(const std::string& nozzle_json)
{
    const std::string body = R"({"result":{"hostname":"A400","machine_name":"Snapmaker Artisan RELOADED",)"
                             R"("moonraker_version":"FabScreen-A400","klippy_state":"ready","nozzle_diameter":)" +
                             nozzle_json + "}}";
    return body;
}

} // namespace

TEST_CASE("SnapmakerFilamentSync combine_filament_type matches upstream", "[moonraker][filamentsync]")
{
    // Ported verbatim from SnapmakerPrinterAgent::combine_filament_type; lock the mapping so a
    // future refactor cannot silently change which preset a slot resolves to.
    CHECK(SnapmakerFilamentSync::combine_filament_type("pla", "") == "PLA");
    CHECK(SnapmakerFilamentSync::combine_filament_type("ABS", "NONE") == "ABS");
    CHECK(SnapmakerFilamentSync::combine_filament_type("PA", "CF") == "PA-CF");
    CHECK(SnapmakerFilamentSync::combine_filament_type("PA", "GF") == "PA-GF");
    CHECK(SnapmakerFilamentSync::combine_filament_type("PLA", "HS") == "PLA HIGH SPEED");
    CHECK(SnapmakerFilamentSync::combine_filament_type("PLA", "SNAPSPEED") == "PLA HIGH SPEED");
    CHECK(SnapmakerFilamentSync::combine_filament_type("PLA", "SILK") == "PLA SILK");
    CHECK(SnapmakerFilamentSync::combine_filament_type("PLA", "WOOD") == "PLA WOOD");
    CHECK(SnapmakerFilamentSync::combine_filament_type("PLA", "MATTE") == "PLA MATTE");
    CHECK(SnapmakerFilamentSync::combine_filament_type("PLA", "MARBLE") == "PLA MARBLE");
    // Unknown sub-type (brand names) falls back to the base type.
    CHECK(SnapmakerFilamentSync::combine_filament_type("PLA", "POLYLITE") == "PLA");
    // Empty base type defaults to PLA, as upstream does (Orca otherwise assumes "PLA" silently).
    CHECK(SnapmakerFilamentSync::combine_filament_type("", "") == "PLA");
}

TEST_CASE("SnapmakerFilamentSync map_filament_type_to_generic_id matches upstream", "[moonraker][filamentsync]")
{
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("PLA") == "OGFL99");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("pla") == "OGFL99");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("PLA-CF") == "OGFL98");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("PLA HIGH SPEED") == "OGFL95");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("ABS") == "OGFB99");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("ASA") == "OGFB98");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("PETG") == "OGFG99");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("PA-CF") == "OGFN98");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("TPU") == "OGFU99");
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("PVA") == "OGFS99");
    // Unknown material maps to the sentinel rather than a bogus id.
    CHECK(SnapmakerFilamentSync::map_filament_type_to_generic_id("UNOBTAINIUM") == UNKNOWN_FILAMENT_ID);
}

TEST_CASE("SnapmakerFilamentSync normalize_color_value", "[moonraker][filamentsync]")
{
    CHECK(SnapmakerFilamentSync::normalize_color_value("FF0000") == "FF0000FF");
    CHECK(SnapmakerFilamentSync::normalize_color_value("#00FF00") == "00FF00FF");
    CHECK(SnapmakerFilamentSync::normalize_color_value("0x0000FF") == "0000FFFF");
    CHECK(SnapmakerFilamentSync::normalize_color_value("11223344") == "11223344");
    CHECK(SnapmakerFilamentSync::normalize_color_value("  ff0000  ") == "FF0000FF");
    // Invalid inputs collapse to the sentinel the screen/Orca both tolerate.
    CHECK(SnapmakerFilamentSync::normalize_color_value("") == "00000000");
    CHECK(SnapmakerFilamentSync::normalize_color_value("XYZ") == "00000000");
}

TEST_CASE("SnapmakerFilamentSync to_screen_rgba", "[moonraker][filamentsync]")
{
    CHECK(SnapmakerFilamentSync::to_screen_rgba("#FF0000") == "FF0000FF");
    CHECK(SnapmakerFilamentSync::to_screen_rgba("FF0000") == "FF0000FF");
    CHECK(SnapmakerFilamentSync::to_screen_rgba("#000000") == "000000FF");
    CHECK(SnapmakerFilamentSync::to_screen_rgba("") == "");
    CHECK(SnapmakerFilamentSync::to_screen_rgba("not-a-colour") == "");
}

TEST_CASE("SnapmakerFilamentSync parse_filament_query reads both loaded slots", "[moonraker][filamentsync]")
{
    std::vector<SnapmakerFilamentSlot> slots;
    std::string                      error;
    REQUIRE(SnapmakerFilamentSync::parse_filament_query(make_query_body(true, true), slots, &error));

    REQUIRE(slots.size() == 2);
    CHECK(slots[0].slot_index == 0);
    CHECK(slots[0].has_filament);
    CHECK(slots[0].tray_type == "ABS");
    CHECK(slots[0].tray_vendor == "Snapmaker");
    CHECK(slots[0].tray_color == "FFFFFFFF");
    CHECK(slots[0].bed_temp == 100);
    CHECK(slots[0].nozzle_temp == 255);

    CHECK(slots[1].slot_index == 1);
    // Sub-type is "" -> base type only.
    CHECK(slots[1].tray_type == "PLA");
    CHECK(slots[1].bed_temp == 0);
}

TEST_CASE("SnapmakerFilamentSync parse_filament_query keeps empty slots as NONE", "[moonraker][filamentsync]")
{
    std::vector<SnapmakerFilamentSlot> slots;
    REQUIRE(SnapmakerFilamentSync::parse_filament_query(make_query_body(false, true), slots));

    REQUIRE(slots.size() == 2);
    CHECK_FALSE(slots[0].has_filament);
    CHECK(slots[0].tray_type.empty()); // is_none_filament() treats this as NONE
    CHECK(slots[1].has_filament);
}

TEST_CASE("SnapmakerFilamentSync parse_filament_query rejects malformed payloads", "[moonraker][filamentsync]")
{
    std::vector<SnapmakerFilamentSlot> slots;
    std::string                      error;

    CHECK_FALSE(SnapmakerFilamentSync::parse_filament_query("{not json", slots, &error));
    CHECK_FALSE(error.empty());

    error.clear();
    CHECK_FALSE(SnapmakerFilamentSync::parse_filament_query(R"({"result":{"status":{}}})", slots, &error));
    CHECK(error == "Missing print_task_config in response");

    error.clear();
    CHECK_FALSE(SnapmakerFilamentSync::parse_filament_query(
        R"({"result":{"status":{"print_task_config":{"filament_exist":[]}}}})", slots, &error));
    CHECK(error == "No filament slots reported");
}

TEST_CASE("SnapmakerFilamentSync parse_server_info reads nozzle diameters", "[moonraker][filamentsync]")
{
    std::vector<std::string> nozzles;
    std::string              name;
    std::string              error;

    REQUIRE(SnapmakerFilamentSync::parse_server_info(make_server_info_body("[0.6,0.4]"), nozzles, name, &error));
    CHECK(nozzles == std::vector<std::string>{"0.6", "0.4"});
    CHECK(name == "Snapmaker Artisan RELOADED");

    // dtype noise from the device (0.4000000059) still canonicalises to "0.4".
    nozzles.clear();
    REQUIRE(SnapmakerFilamentSync::parse_server_info(make_server_info_body("[0.4000000059]"), nozzles, name));
    CHECK(nozzles == std::vector<std::string>{"0.4"});

    // Unsupported diameter is dropped rather than propagated into a preset lookup.
    nozzles.clear();
    REQUIRE(SnapmakerFilamentSync::parse_server_info(make_server_info_body("[0.4,0.5]"), nozzles, name));
    CHECK(nozzles == std::vector<std::string>{"0.4"});
}

TEST_CASE("SnapmakerFilamentSync parse_server_info rejects payloads without nozzles", "[moonraker][filamentsync]")
{
    std::vector<std::string> nozzles;
    std::string              name;
    std::string              error;

    CHECK_FALSE(SnapmakerFilamentSync::parse_server_info(
        R"({"result":{"machine_name":"X"}})", nozzles, name, &error));
    CHECK(error == "Missing nozzle_diameter in response");

    error.clear();
    CHECK_FALSE(SnapmakerFilamentSync::parse_server_info(
        R"({"result":{"nozzle_diameter":[0.5]}})", nozzles, name, &error));
    CHECK(error == "No usable nozzle_diameter reported");
}

TEST_CASE("SnapmakerFilamentSync build_ams_payload_json mirrors upstream BBL shape", "[moonraker][filamentsync]")
{
    std::vector<SnapmakerFilamentSlot> slots;
    REQUIRE(SnapmakerFilamentSync::parse_filament_query(make_query_body(true, false), slots));

    // Two slots -> one AMS unit, lanes 0..1 (max_lane_index == 1).
    const nlohmann::json payload = SnapmakerFilamentSync::build_ams_payload_json(1, 1, slots);

    CHECK(payload["ams_exist_bits"] == "1");
    // Only slot 0 has filament -> bit 0 set.
    CHECK(payload["tray_exist_bits"] == "1");

    REQUIRE(payload["ams"].size() == 1);
    const nlohmann::json& unit = payload["ams"][0];
    CHECK(unit["id"] == "0");
    CHECK(unit["info"] == "0002");

    REQUIRE(unit["tray"].size() == 2);
    CHECK(unit["tray"][0]["id"] == "0");
    CHECK(unit["tray"][0]["tray_type"] == "ABS");
    // Colour normalised to RRGGBBAA in the payload.
    CHECK(unit["tray"][0]["tray_color"] == "FFFFFFFF");
    CHECK(unit["tray"][0]["bed_temp"] == "100");
    CHECK(unit["tray"][0]["nozzle_temp_max"] == "255");

    // Empty lane keeps the placeholder shape the BBL parser expects.
    CHECK(unit["tray"][1]["tray_type"] == "");
    CHECK(unit["tray"][1]["tray_color"] == "00000000");
    CHECK(unit["tray"][1]["tray_slot_placeholder"] == "1");
}

TEST_CASE("SnapmakerFilamentSync build_ams_payload_json sets tray_exist_bits for both slots", "[moonraker][filamentsync]")
{
    std::vector<SnapmakerFilamentSlot> slots;
    REQUIRE(SnapmakerFilamentSync::parse_filament_query(make_query_body(true, true), slots));

    const nlohmann::json payload = SnapmakerFilamentSync::build_ams_payload_json(1, 1, slots);
    // Two lanes loaded -> bits 0 and 1 -> 0x3.
    CHECK(payload["tray_exist_bits"] == "3");
}

TEST_CASE("SnapmakerFilamentSync wrap_for_parse_json adds the print envelope", "[moonraker][filamentsync]")
{
    const nlohmann::json inner = SnapmakerFilamentSync::build_ams_payload_json(1, 1, {});
    const nlohmann::json wrapped = SnapmakerFilamentSync::wrap_for_parse_json(inner);

    // MachineObject::parse_json() unwraps j["print"], so the AMS tree must sit underneath it.
    REQUIRE(wrapped.contains("print"));
    CHECK(wrapped["print"].contains("ams"));
    CHECK(wrapped["print"]["ams_exist_bits"] == "1");
}

TEST_CASE("SnapmakerFilamentSync resolve_preset_ids falls back to generic ids without a bundle", "[moonraker][filamentsync]")
{
    std::vector<SnapmakerFilamentSlot> slots;
    REQUIRE(SnapmakerFilamentSync::parse_filament_query(make_query_body(true, false), slots));

    // No PresetBundle available -> the hard-coded OrcaFilamentLibrary mapping is used, which
    // is exactly upstream's fallback branch.
    SnapmakerFilamentSync::resolve_preset_ids(nullptr, slots);

    CHECK(slots[0].tray_info_idx == "OGFB99"); // ABS
    CHECK(slots[1].tray_info_idx.empty());     // unloaded slot is left alone
}
