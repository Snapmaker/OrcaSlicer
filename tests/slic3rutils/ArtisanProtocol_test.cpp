#include "catch_main.hpp"

#include "slic3r/Utils/ArtisanPrintProtocol.hpp"

#include <catch2/catch_approx.hpp>
#include <nlohmann/json.hpp>

using namespace Slic3r;
using namespace Slic3r::Artisan;

TEST_CASE("Artisan discovery reply parses name/ip/model", "[ArtisanProtocol]")
{
    auto dev = parse_discovery_response("Artisan-01@192.168.10.23|model:Snapmaker Artisan|SACP:1", "10.0.0.1");
    REQUIRE(dev.has_value());
    REQUIRE(dev->name == "Artisan-01");
    REQUIRE(dev->ip == "192.168.10.23");
    REQUIRE(dev->model == "Snapmaker Artisan");
    REQUIRE(dev->online);
    REQUIRE(dev->display_model() == "Snapmaker Artisan");

    auto reloaded = parse_discovery_response("A400 台架@192.168.10.31|model:Snapmaker Artisan RELOADED|SACP:1");
    REQUIRE(reloaded.has_value());
    REQUIRE(reloaded->name == "A400 台架");
    REQUIRE(reloaded->model == "Snapmaker Artisan RELOADED");

    REQUIRE(!parse_discovery_response("garbage", "192.168.10.9").has_value());
    auto fallback = parse_discovery_response("A@|model:Snapmaker Artisan|SACP:1", "192.168.10.9");
    REQUIRE(fallback.has_value());
    REQUIRE(fallback->ip == "192.168.10.9");
}

TEST_CASE("Artisan /server/info parses capabilities and nozzle diameters", "[ArtisanProtocol]")
{
    nlohmann::json j = {
        {"machine_name", "Artisan-01"},
        {"fw_version", "V2.3.4-sbz6"},
        {"app_version", "3.0.0"},
        {"machine_mode", "FDM"},
        {"emergency_stop", false},
        {"orca_3mf", true},
        {"plate_start", true},
        {"preprint_leveling", true},
        {"extruder_map", true},
        {"min_orca_version", "2.3.9"},
        {"nozzle_diameter", {0.4, 0.6}},
    };
    Info info = parse_server_info(j);
    REQUIRE(info.machine_name == "Artisan-01");
    REQUIRE(info.fw_version == "V2.3.4-sbz6");
    REQUIRE(info.capabilities.orca_3mf);
    REQUIRE(info.capabilities.preprint_leveling);
    REQUIRE(info.capabilities.extruder_map);
    REQUIRE(info.nozzle_diameters.size() == 2);
    REQUIRE(info.nozzle_diameters[1] == Catch::Approx(0.6f));

    Info wrapped = parse_server_info(nlohmann::json{{"result", j}});
    REQUIRE(wrapped.capabilities.orca_3mf);
    REQUIRE(wrapped.capabilities.plate_start);
    REQUIRE(wrapped.machine_name == "Artisan-01");
    REQUIRE(wrapped.nozzle_diameters.size() == 2);

    Info old = parse_server_info(nlohmann::json::object());
    REQUIRE(!old.capabilities.orca_3mf);
}

TEST_CASE("Artisan objects/query status maps print state and slots", "[ArtisanProtocol]")
{
    nlohmann::json status = {
        {"print_stats", {{"state", "printing"}, {"filename", "a.gcode.3mf"},
                         {"print_duration", 120.0}, {"total_duration", 600.0},
                         {"current_layer", 4}, {"total_layer", 20}}},
        {"virtual_sdcard", {{"progress", 0.25}, {"is_active", true}}},
        {"print_task_config", {
            {"filament_type", {"PLA", "PETG"}},
            {"filament_exist", {true, false}},
            {"filament_color_rgba", {"FF0000FF", "#00FF0080"}},
            {"filament_vendor", {"Snapmaker", ""}},
        }},
        {"filament_detect", {{"info", nlohmann::json::array()}}},
    };
    nlohmann::json root = {{"result", {{"status", status}, {"eventtime", 12}}}};

    Status s = parse_status(root);
    REQUIRE(s.state == "printing");
    REQUIRE(s.filename == "a.gcode.3mf");
    REQUIRE(s.current_layer == 4);
    REQUIRE(s.total_layer == 20);
    REQUIRE(s.progress == Catch::Approx(0.25f));
    REQUIRE(s.busy());
    REQUIRE(!s.idle());
    REQUIRE(s.slots.size() == 2);
    REQUIRE(s.slots[0].present);
    REQUIRE(!s.slots[1].present);
    REQUIRE(s.slots[0].color == "FF0000FF");
    REQUIRE(s.slots[1].color == "00FF0080");
}

TEST_CASE("Artisan preprint leveling is an explicit screen status", "[ArtisanProtocol]")
{
    nlohmann::json status = {
        {"print_stats", {{"state", "standby"}, {"filename", ""},
                         {"preprint_leveling", true}}},
        {"virtual_sdcard", {{"progress", 0.0}, {"is_active", false}}},
    };
    nlohmann::json root = {{"result", {{"status", status}}}};

    Status s = parse_status(root);
    REQUIRE(s.state == "leveling");
    REQUIRE(s.busy());
    REQUIRE(!s.idle());

    nlohmann::json calibrating = {
        {"print_stats", {{"state", "standby"}, {"filename", ""},
                         {"machine_status", 33}}},
        {"virtual_sdcard", {{"progress", 0.0}, {"is_active", false}}},
    };
    Status c = parse_status(nlohmann::json{{"result", {{"status", calibrating}}}});
    REQUIRE(c.state == "calibrating");
    REQUIRE(c.busy());
    REQUIRE(!c.idle());
}

TEST_CASE("Artisan start payload is 1-based and includes leveling", "[ArtisanProtocol]")
{
    nlohmann::json j = build_start_payload("x.gcode.3mf", 2, true);
    REQUIRE(j["filename"] == "x.gcode.3mf");
    REQUIRE(j["plate"] == 2);
    REQUIRE(j["leveling"] == true);

    nlohmann::json d = build_start_payload("x.gcode.3mf", 0, false);
    REQUIRE(!d.contains("plate"));
    REQUIRE(d["leveling"] == false);
}

TEST_CASE("Artisan colors/types normalize and compare", "[ArtisanProtocol]")
{
    REQUIRE(normalize_color("#ff0000") == "FF0000FF");
    REQUIRE(normalize_color("00FF00AA") == "00FF00AA");
    REQUIRE(normalize_color("garbage") == "FFFFFFFF");
    REQUIRE(colors_close("FF0000FF", "#FE0101"));
    REQUIRE(!colors_close("FF0000FF", "0000FFFF"));
    REQUIRE(colors_close("FFFFFFFF", "0000FFFF")); // unknown is neutral

    REQUIRE(types_compatible("PLA", "pla"));
    REQUIRE(types_compatible("PLA+", "PLA"));
    REQUIRE(types_compatible("UNKNOWN", "PETG"));
    REQUIRE(!types_compatible("PLA", "PETG"));
}

TEST_CASE("Artisan slot match hard/soft rules", "[ArtisanProtocol]")
{
    Slot slot;
    slot.type    = "PLA";
    slot.color   = "FF0000FF";
    slot.present = true;

    FilamentUse want;
    want.type  = "PLA";
    want.color = "FF0000FF";

    SlotMatch ok = match_slot(slot, want, 0.4f, 0.4f);
    REQUIRE(ok.present);
    REQUIRE(ok.type_ok);
    REQUIRE(ok.color_ok);
    REQUIRE(ok.diameter_ok);
    REQUIRE(!ok.hard_blocked());

    FilamentUse swapped;
    swapped.type  = "PLA";
    swapped.color = "00FF00FF";
    SlotMatch color_mismatch = match_slot(slot, swapped, 0.4f, 0.4f);
    REQUIRE(!color_mismatch.color_ok);
    REQUIRE(!color_mismatch.hard_blocked()); // color is a warning, not a hard block

    FilamentUse wrong_type;
    wrong_type.type = "PETG";
    wrong_type.color = "FF0000FF";
    REQUIRE(match_slot(slot, wrong_type, 0.4f, 0.4f).hard_blocked());

    Slot missing = slot;
    missing.present = false;
    REQUIRE(match_slot(missing, want, 0.4f, 0.4f).hard_blocked());

    REQUIRE(match_slot(slot, want, 0.4f, 0.6f).hard_blocked());
}

TEST_CASE("Artisan HTTP errors map to stable codes", "[ArtisanProtocol]")
{
    REQUIRE(parse_http_error(HttpPhase::Key, 401, "").code == HttpErrorCode::Auth);
    REQUIRE(parse_http_error(HttpPhase::Key, 503, "").code == HttpErrorCode::RemoteOff);

    auto busy = parse_http_error(HttpPhase::Start, 409, "Cannot start print (busy (screen task running))");
    REQUIRE(busy.code == HttpErrorCode::Busy);

    REQUIRE(parse_http_error(HttpPhase::Start, 409, "Cannot start print (invalid plate 9)").code ==
            HttpErrorCode::InvalidPlate);
    REQUIRE(parse_http_error(HttpPhase::Start, 409, "Cannot start print (3mf unsupported)").code ==
            HttpErrorCode::Unsupported3mf);
    REQUIRE(parse_http_error(HttpPhase::Start, 409, "Cannot start print (wrong printer model Snapmaker J1)").code ==
            HttpErrorCode::WrongPrinterModel);
    REQUIRE(parse_http_error(HttpPhase::Start, 409, "Cannot start print (leveling active)").code ==
            HttpErrorCode::LevelingActive);

    REQUIRE(parse_http_error(HttpPhase::Upload, 0, "", "timeout").code == HttpErrorCode::Timeout);
    REQUIRE(parse_http_error(HttpPhase::Upload, 0, "", "connection refused").code == HttpErrorCode::Network);
    REQUIRE(parse_http_error(HttpPhase::Upload, 500, "boom").code == HttpErrorCode::Server);

    REQUIRE(parse_http_error(HttpPhase::ExtruderMap, 409, "{\"reason\":\"unsupported\"}").code ==
            HttpErrorCode::MapUnsupported);
    REQUIRE(parse_http_error(HttpPhase::ExtruderMap, 409, "{\"reason\":\"busy\"}").code ==
            HttpErrorCode::MapBusy);
}

TEST_CASE("Artisan device JSON round-trips", "[ArtisanProtocol]")
{
    Device d;
    d.name = "Artisan-01";
    d.ip = "192.168.10.23";
    d.port = 8080;
    d.api_key = "secret";
    d.model = "Snapmaker Artisan RELOADED";
    d.leveling = false;
    Device back = device_from_json(nlohmann::json::parse(device_to_json(d)));
    REQUIRE(back.name == d.name);
    REQUIRE(back.ip == d.ip);
    REQUIRE(back.port == 8080);
    REQUIRE(back.api_key == d.api_key);
    REQUIRE(back.model == d.model);
    REQUIRE(back.leveling == false);
}

TEST_CASE("Artisan formatting helpers", "[ArtisanProtocol]")
{
    REQUIRE(format_duration(0) == "—");
    REQUIRE(format_duration(8040) == "2h 14m");
    REQUIRE(format_duration(125) == "2m 05s");
    REQUIRE(format_weight(86.44) == "86.4 g");
}
