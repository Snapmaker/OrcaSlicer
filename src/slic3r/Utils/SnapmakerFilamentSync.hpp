#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r {

class PresetBundle;
class PresetCollection;

// One filament slot as reported by a Snapmaker printer through the Moonraker-compatible
// PrintHost layer. Field set mirrors upstream OrcaSlicer's
// MoonrakerPrinterAgent::AmsTrayData so the ported logic below behaves identically.
struct SnapmakerFilamentSlot
{
    int         slot_index   = 0;   // 0-based, maps to the extruder/nozzle position
    bool        has_filament = false;
    std::string tray_type;          // combined type, e.g. "PLA", "PA-CF", "PLA HIGH SPEED"
    std::string tray_vendor;        // vendor as reported, e.g. "Snapmaker" ("" = unknown)
    std::string tray_color;         // raw RGBA as reported, e.g. "FFFFFFFF" / "#RRGGBB"
    std::string tray_info_idx;      // resolved preset filament id ("" when unresolved)
    int         bed_temp    = 0;    // NFC profile bed temp, 0 = unknown
    int         nozzle_temp = 0;    // NFC profile first-layer temp, 0 = unknown
};

// Snapmaker's Moonraker dialect for filament/nozzle information.
//
// This is the standard protocol pre-fork OrcaSlicer already spoke (upstream's
// SnapmakerPrinterAgent, a MoonrakerPrinterAgent subclass), restored here as a plain module.
// Nothing in this file is specific to a printer model: which devices are allowed to use it is
// a policy decision made by the caller (see Plater.cpp's entry-point gate).
//
// Ported verbatim from upstream:
//   * SnapmakerPrinterAgent::fetch_filament_info
//   * SnapmakerPrinterAgent::combine_filament_type
//   * SnapmakerPrinterAgent::find_closest_color_preset_by_vendor_and_type
//   * MoonrakerPrinterAgent::map_filament_type_to_generic_id
//   * MoonrakerPrinterAgent::normalize_color_value
//   * MoonrakerPrinterAgent::build_ams_payload
//
// The only fork adaptation is payload delivery: upstream hands the BBL-shaped AMS payload to
// DevFilaSystemParser::ParseV1_0() (2.5's DeviceCore), while this fork feeds the identical
// payload to MachineObject::parse_json() wrapped in its {"print": ...} envelope.
//
// This translation unit is free of GUI dependencies so it can be unit tested standalone;
// the GUI-side delivery lives in Plater.cpp.
class SnapmakerFilamentSync
{
public:
    // ---- HTTP (blocking; call from a worker thread) ----
    //
    // Addressing is (base_url, api_key) rather than a PrintHost subclass: the screen
    // serves the same endpoints whether the user configured it as Octo/Klipper or
    // Moonraker, and both host types authenticate with X-Api-Key. Callers pass the
    // connected host's get_host() and the preset's printhost_apikey.

    // GET /printer/objects/query?print_task_config&filament_detect -> filament slots
    static bool fetch_filament_slots(const std::string& base_url, const std::string& api_key,
                                     std::vector<SnapmakerFilamentSlot>& out,
                                     std::string* error = nullptr);

    // GET /server/info -> nozzle diameters (canonical "0.2"/"0.4"/"0.6"/"0.8") and device name.
    // Standard Moonraker serves /server/info for identity; the nozzle_diameter array is a
    // Snapmaker screen addition (vanilla Klipper would need configfile instead, which this
    // dialect does not expose).
    static bool fetch_nozzle_info(const std::string& base_url, const std::string& api_key,
                                  std::vector<std::string>& nozzles,
                                  std::string& device_name,
                                  std::string* error = nullptr);

    // POST /server/filament_color {slot, rgba} -> persist a slot colour on the device
    static bool write_slot_color(const std::string& base_url, const std::string& api_key,
                                 int slot, const std::string& rgba);

    // ---- parsing (pure; unit-testable with fixtures) ----

    // Parse a raw /printer/objects/query?print_task_config&filament_detect response body.
    // Returns false (with *error filled) when the payload carries no usable slot array.
    static bool parse_filament_query(const std::string& body,
                                     std::vector<SnapmakerFilamentSlot>& out,
                                     std::string* error = nullptr);

    // Parse a raw /server/info response body. Nozzle diameters are taken from the device's
    // nozzle_diameter array; values outside the four shipped diameters are dropped.
    static bool parse_server_info(const std::string& body,
                                  std::vector<std::string>& nozzles,
                                  std::string& dev_name,
                                  std::string* error = nullptr);

    // Resolve tray_info_idx for every slot that has filament, using the same preference order
    // as upstream SnapmakerPrinterAgent::fetch_filament_info:
    //   1. vendor + type + closest colour (manufacturer-specific profile)
    //   2. generic preset by type (PresetCollection::filament_id_by_type)
    //   3. hard-coded OrcaFilamentLibrary id (map_filament_type_to_generic_id) when no bundle
    static void resolve_preset_ids(PresetBundle* bundle, std::vector<SnapmakerFilamentSlot>& slots);

    // ---- AMS payload ----

    // Build the BBL-shaped AMS payload upstream's build_ams_payload() builds, WITHOUT the
    // {"print": ...} envelope (i.e. the inner object). The fork's MachineObject::parse_json()
    // expects the envelope, so callers wrap it (see wrap_for_parse_json()).
    static nlohmann::json build_ams_payload_json(int ams_count, int max_lane_index,
                                                 const std::vector<SnapmakerFilamentSlot>& slots);

    // Wrap an inner AMS payload into the {"print": ...} envelope MachineObject::parse_json()
    // (this fork) consumes. Exposed for tests that assert the exact shape.
    static nlohmann::json wrap_for_parse_json(const nlohmann::json& ams_payload);

    // ---- ported upstream helpers (public for unit tests) ----

    // SnapmakerPrinterAgent::combine_filament_type
    static std::string combine_filament_type(const std::string& type, const std::string& sub_type);

    // MoonrakerPrinterAgent::map_filament_type_to_generic_id
    static std::string map_filament_type_to_generic_id(const std::string& filament_type);

    // MoonrakerPrinterAgent::normalize_color_value -> "RRGGBBAA" ("00000000" when invalid)
    static std::string normalize_color_value(const std::string& color);

    // SnapmakerPrinterAgent: pick the visible, compatible, system base filament preset of
    // `vendor_name` + `filament_type` whose colour is closest to `color_rgba` (RRGGBBAA, alpha
    // ignored). Returns the preset's filament_id, or "" when none matched.
    static std::string find_closest_color_preset_by_vendor_and_type(const PresetCollection& filaments,
                                                                    const std::string& vendor_name,
                                                                    const std::string& filament_type,
                                                                    const std::string& color_rgba);

    // Convert a slicer-side "#RRGGBB" colour into the RRGGBBAA string the device's
    // POST /server/filament_color accepts. Returns "" when the input is unusable.
    static std::string to_screen_rgba(const std::string& slicer_hex);

private:
    // One blocking GET returning a 200 body. Private member so the transport stays an
    // implementation detail of this module.
    static bool http_get_body(const std::string& url, const std::string& api_key,
                              std::string& body, std::string& error);
};

} // namespace Slic3r
