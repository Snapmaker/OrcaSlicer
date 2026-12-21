#include "SnapmakerFilamentSync.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>

#include <boost/algorithm/string/trim.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>

#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"

namespace Slic3r {

namespace {

// Safely access a parallel array by index, returning a fallback if out of bounds.
// Ported verbatim from upstream SnapmakerPrinterAgent.cpp.
template<typename T>
T safe_at(const std::vector<T>& vec, int index, const T& fallback)
{
    return (index >= 0 && index < static_cast<int>(vec.size())) ? vec[index] : fallback;
}

// The four nozzle diameters the slicer ships presets for. The screen reports a float;
// map it onto one of these so preset lookups use the canonical string ("0.4", not
// "0.400000") and dtype noise does not leak into names.
const char* canonical_nozzle_diameter(double value)
{
    static const char* k_diameters[] = {"0.2", "0.4", "0.6", "0.8"};
    for (const char* text : k_diameters) {
        if (std::abs(value - std::stod(text)) < 1e-3)
            return text;
    }
    return nullptr;
}

// Null-safe variant of DynamicConfig::opt_string(key, idx). The 2-arg overload dereferences
// option<ConfigOptionStrings>(key) without a check, so a preset that does not define the key
// (or defines it with fewer entries) would crash. Returns "" in those cases, which matches the
// semantic the matcher below wants ("unknown vendor/type/colour").
std::string safe_opt_string(const DynamicPrintConfig& cfg, const std::string& key, unsigned int idx)
{
    const auto* opt = cfg.option<ConfigOptionStrings>(key);
    if (opt == nullptr || idx >= opt->values.size())
        return std::string();
    return opt->values[idx];
}

} // anonymous namespace

std::string SnapmakerFilamentSync::combine_filament_type(const std::string& type, const std::string& sub_type)
{
    // Ported verbatim from upstream SnapmakerPrinterAgent::combine_filament_type.
    std::string base = type;
    std::string sub  = sub_type;
    boost::trim(base);
    boost::trim(sub);
    std::transform(base.begin(), base.end(), base.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    std::transform(sub.begin(), sub.end(), sub.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });

    if (base.empty())
        return "PLA";

    if (sub.empty() || sub == "NONE")
        return base;

    if (sub == "CF")
        return base + "-CF";
    if (sub == "GF")
        return base + "-GF";
    if (sub == "SNAPSPEED" || sub == "HS")
        return base + " HIGH SPEED";
    if (sub == "SILK")
        return base + " SILK";
    if (sub == "WOOD")
        return base + " WOOD";
    if (sub == "MATTE")
        return base + " MATTE";
    if (sub == "MARBLE")
        return base + " MARBLE";

    // Unrecognized sub-type (brand names like Polylite, Basic, etc.) -- use base type only
    return base;
}

std::string SnapmakerFilamentSync::map_filament_type_to_generic_id(const std::string& filament_type)
{
    // Ported verbatim from upstream MoonrakerPrinterAgent::map_filament_type_to_generic_id.
    std::string upper = filament_type;
    boost::trim(upper);
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });

    // Map to OrcaFilamentLibrary preset IDs (compatible with all printers)
    // Source: resources/profiles/OrcaFilamentLibrary/filament/

    // PLA variants
    if (upper == "PLA")           return "OGFL99";
    if (upper == "PLA-CF")        return "OGFL98";
    if (upper == "PLA SILK" || upper == "PLA-SILK") return "OGFL96";
    if (upper == "PLA HIGH SPEED" || upper == "PLA-HS" || upper == "PLA HS") return "OGFL95";

    // ABS/ASA variants
    if (upper == "ABS")           return "OGFB99";
    if (upper == "ASA")           return "OGFB98";

    // PETG/PET variants
    if (upper == "PETG" || upper == "PET") return "OGFG99";
    if (upper == "PCTG")          return "OGFG97";

    // PA/Nylon variants
    if (upper == "PA" || upper == "NYLON") return "OGFN99";
    if (upper == "PA-CF")         return "OGFN98";
    if (upper == "PPA" || upper == "PPA-CF") return "OGFN97";
    if (upper == "PPA-GF")        return "OGFN96";

    // PC variants
    if (upper == "PC")            return "OGFC99";

    // PP/PE variants
    if (upper == "PE")            return "OGFP99";
    if (upper == "PP")            return "OGFP97";

    // Support materials
    if (upper == "PVA")           return "OGFS99";
    if (upper == "HIPS")          return "OGFS98";
    if (upper == "BVOH")          return "OGFS97";

    // TPU variants
    if (upper == "TPU")           return "OGFU99";

    // Other materials
    if (upper == "EVA")           return "OGFR99";
    if (upper == "PHA")           return "OGFR98";
    if (upper == "COPE")          return "OGFLC99";
    if (upper == "SBS")           return "OFLSBS99";

    // Unknown material
    return UNKNOWN_FILAMENT_ID;
}

std::string SnapmakerFilamentSync::normalize_color_value(const std::string& color)
{
    // Ported verbatim from upstream MoonrakerPrinterAgent::normalize_color_value.
    std::string value = color;
    boost::trim(value);

    // Remove 0x or 0X prefix if present
    if (value.size() >= 2 && (value.rfind("0x", 0) == 0 || value.rfind("0X", 0) == 0)) {
        value = value.substr(2);
    }
    // Remove # prefix if present
    if (!value.empty() && value[0] == '#') {
        value = value.substr(1);
    }

    // Extract only hex digits
    std::string normalized;
    for (char c : value) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            normalized.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }

    // If 6 hex digits, add FF alpha
    if (normalized.size() == 6) {
        normalized += "FF";
    }

    // Validate length - return default if invalid
    if (normalized.size() != 8) {
        return "00000000";
    }
    return normalized;
}

std::string SnapmakerFilamentSync::find_closest_color_preset_by_vendor_and_type(const PresetCollection& filaments,
                                                                              const std::string&      vendor_name,
                                                                              const std::string&      filament_type,
                                                                              const std::string&      color_rgba)
{
    // Ported from upstream SnapmakerPrinterAgent.cpp; the only change is iterating with
    // this fork's operator()() (a std::deque) instead of upstream's get_presets() (a vector).
    std::string best_match_id       = "";
    int         best_color_distance = 0xffffffff;

    // Guarded: substr(0, length - 2) below underflows for a string shorter than 2 chars, which
    // upstream's unguarded version would turn into a std::stoul() throw.
    if (color_rgba.size() < 2)
        return best_match_id;

    for (const auto& p : filaments()) {
        if (p.is_visible && p.is_compatible &&
            // Filament profile must be detached from parent to be considered for matching
            filaments.get_preset_base(p) == &p && safe_opt_string(p.config, "filament_vendor", 0u) == vendor_name &&
            safe_opt_string(p.config, "filament_type", 0u) == filament_type) {
            // The printer returns RGBA in the format RRGGBBAA, but profiles store color as #RRGGBB,
            // so we must remove # and ignore alpha channel for distance calculation.
            unsigned int target_color_value = std::stoul(color_rgba.substr(0, color_rgba.length() - 2), nullptr, 16);

            std::string  p_color       = safe_opt_string(p.config, "default_filament_colour", 0u);
            unsigned int p_color_value = 0;
            if (!p_color.empty()) {
                unsigned int hash_pos = p_color.find("#");
                const std::string profile_rgb = p_color.substr(hash_pos != std::string::npos ? hash_pos + 1 : 0);
                if (!profile_rgb.empty())
                    p_color_value = std::stoul(profile_rgb, nullptr, 16);
            }
            // else: default to black if no color specified in profile (or the value is unusable).

            // Calculate Euclidean color distance in RGB space
            int          dr       = ((target_color_value & 0xff) - (p_color_value & 0xff));
            int          dg       = (((target_color_value >> 8) & 0xff) - ((p_color_value >> 8) & 0xff));
            int          db       = (((target_color_value >> 16) & 0xff) - ((p_color_value >> 16) & 0xff));
            unsigned int distance = dr * dr + dg * dg + db * db;

            if (distance < best_color_distance) {
                best_color_distance = distance;
                best_match_id       = p.filament_id;
            }
        }
    }
    return best_match_id;
}

bool SnapmakerFilamentSync::parse_filament_query(const std::string& body,
                                               std::vector<SnapmakerFilamentSlot>& out,
                                               std::string* error)
{
    out.clear();

    auto json = nlohmann::json::parse(body, nullptr, false, true);
    if (json.is_discarded()) {
        if (error) *error = "Invalid JSON response";
        return false;
    }

    // Navigate to result.status.print_task_config (Moonraker response envelope).
    if (!json.contains("result") || !json["result"].contains("status") ||
        !json["result"]["status"].contains("print_task_config")) {
        if (error) *error = "Missing print_task_config in response";
        return false;
    }

    auto& ptc = json["result"]["status"]["print_task_config"];

    // Parallel arrays, mirrored on filament_exist (the device always reports all five).
    auto filament_exist    = ptc.value("filament_exist", std::vector<bool>{});
    auto filament_type     = ptc.value("filament_type", std::vector<std::string>{});
    auto filament_sub_type = ptc.value("filament_sub_type", std::vector<std::string>{});
    auto filament_color    = ptc.value("filament_color_rgba", std::vector<std::string>{});
    auto filament_vendor   = ptc.value("filament_vendor", std::vector<std::string>{});

    const int slot_count = static_cast<int>(filament_exist.size());
    if (slot_count == 0) {
        if (error) *error = "No filament slots reported";
        return false;
    }

    // NFC filament_detect carries the profile temperatures (optional).
    nlohmann::json nfc_info;
    if (json["result"]["status"].contains("filament_detect") &&
        json["result"]["status"]["filament_detect"].contains("info")) {
        nfc_info = json["result"]["status"]["filament_detect"]["info"];
    }

    static const std::string empty_str;
    static const std::string default_color = "FFFFFFFF";

    out.reserve(slot_count);
    for (int i = 0; i < slot_count; ++i) {
        SnapmakerFilamentSlot slot;
        slot.slot_index   = i;
        slot.has_filament = filament_exist[i];

        if (slot.has_filament) {
            slot.tray_type   = combine_filament_type(safe_at(filament_type, i, empty_str),
                                                     safe_at(filament_sub_type, i, empty_str));
            slot.tray_vendor = safe_at(filament_vendor, i, empty_str);
            slot.tray_color  = safe_at(filament_color, i, default_color);

            // Extract NFC temperature data if available
            if (nfc_info.is_array() && i < static_cast<int>(nfc_info.size()) && nfc_info[i].is_object()) {
                auto&       nfc_slot = nfc_info[i];
                std::string vendor   = nfc_slot.value("VENDOR", "NONE");
                if (vendor != "NONE" && !vendor.empty()) {
                    slot.bed_temp    = nfc_slot.value("BED_TEMP", 0);
                    slot.nozzle_temp = nfc_slot.value("FIRST_LAYER_TEMP", 0);
                }
            }
        }

        out.emplace_back(std::move(slot));
    }
    return true;
}

bool SnapmakerFilamentSync::parse_server_info(const std::string& body,
                                            std::vector<std::string>& nozzles,
                                            std::string& dev_name,
                                            std::string* error)
{
    nozzles.clear();
    dev_name.clear();

    auto json = nlohmann::json::parse(body, nullptr, false, true);
    if (json.is_discarded()) {
        if (error) *error = "Invalid JSON response";
        return false;
    }

    // Same envelope tolerance as upstream MoonrakerPrinterAgent::fetch_device_info.
    nlohmann::json result = json.contains("result") ? json["result"] : json;
    dev_name              = result.value("machine_name", result.value("hostname", ""));

    const auto nd = result.find("nozzle_diameter");
    if (nd == result.end() || !nd->is_array()) {
        if (error) *error = "Missing nozzle_diameter in response";
        return false;
    }

    for (const auto& value : *nd) {
        double diameter = value.is_number() ? value.get<double>() : 0.0;
        if (!value.is_number() && value.is_string()) {
            // Tolerate a string form ("0.4") in case a firmware revision reports it that way.
            try {
                diameter = std::stod(value.get<std::string>());
            } catch (...) {
                continue;
            }
        }
        if (const char* canonical = canonical_nozzle_diameter(diameter))
            nozzles.emplace_back(canonical);
    }

    if (nozzles.empty()) {
        if (error) *error = "No usable nozzle_diameter reported";
        return false;
    }
    return true;
}

void SnapmakerFilamentSync::resolve_preset_ids(PresetBundle* bundle, std::vector<SnapmakerFilamentSlot>& slots)
{
    // Ported from upstream SnapmakerPrinterAgent::fetch_filament_info (preset resolution block).
    for (auto& slot : slots) {
        if (!slot.has_filament)
            continue;

        if (bundle != nullptr) {
            // Try to find a matching preset for this filament based on vendor, type and color.
            // If not found, fall back to the traditional search by generic type mapping.
            //
            // The colour is normalized to a fixed RRGGBBAA first: upstream's matcher slices
            // color_rgba with substr(0, length - 2), which underflows on a short/invalid device
            // string. Normalizing also guarantees std::stoul() sees legal hex.
            std::string filament_id;
            try {
                filament_id = find_closest_color_preset_by_vendor_and_type(
                    bundle->filaments, slot.tray_vendor, slot.tray_type,
                    normalize_color_value(slot.tray_color));
            } catch (...) {
                // Defensive: a malformed colour in a *preset* (not the device) would throw inside
                // std::stoul; fall through to the generic mapping below rather than failing sync.
                filament_id.clear();
            }

            if (!filament_id.empty()) {
                slot.tray_info_idx = filament_id;
                BOOST_LOG_TRIVIAL(info) << "Artisan RELOADED filament sync: matched manufacturer profile for slot "
                                        << slot.slot_index << ": " << filament_id;
            } else {
                slot.tray_info_idx = bundle->filaments.filament_id_by_type(slot.tray_type);
            }
        } else {
            slot.tray_info_idx = map_filament_type_to_generic_id(slot.tray_type);
        }
    }
}

nlohmann::json SnapmakerFilamentSync::build_ams_payload_json(int ams_count, int max_lane_index,
                                                           const std::vector<SnapmakerFilamentSlot>& slots)
{
    // Ported from upstream MoonrakerPrinterAgent::build_ams_payload, up to and including the
    // BBL-shaped JSON construction. Upstream then calls DevFilaSystemParser::ParseV1_0(); this
    // fork delivers the payload through MachineObject::parse_json() instead.
    nlohmann::json ams_json  = nlohmann::json::object();
    nlohmann::json ams_array = nlohmann::json::array();

    unsigned long ams_exist_bits  = 0;
    unsigned long tray_exist_bits = 0;

    for (int ams_id = 0; ams_id < ams_count; ++ams_id) {
        ams_exist_bits |= (1UL << ams_id);

        nlohmann::json ams_unit = nlohmann::json::object();
        ams_unit["id"]          = std::to_string(ams_id);
        ams_unit["info"]        = "0002"; // treat as AMS_LITE

        nlohmann::json tray_array           = nlohmann::json::array();
        int            max_slot_in_this_ams = std::min(3, max_lane_index - ams_id * 4);
        for (int slot_id = 0; slot_id <= max_slot_in_this_ams; ++slot_id) {
            int slot_index = ams_id * 4 + slot_id;

            // Find tray with matching slot_index
            const SnapmakerFilamentSlot* tray = nullptr;
            for (const auto& t : slots) {
                if (t.slot_index == slot_index) {
                    tray = &t;
                    break;
                }
            }

            nlohmann::json tray_json;
            tray_json["id"]      = std::to_string(slot_id);
            tray_json["tag_uid"] = "0000000000000000";

            if (tray && tray->has_filament) {
                tray_exist_bits |= (1UL << slot_index);

                tray_json["tray_info_idx"] = tray->tray_info_idx;
                tray_json["tray_type"]     = tray->tray_type;
                tray_json["tray_color"]    = normalize_color_value(tray->tray_color);

                // Add temperature data if provided
                if (tray->bed_temp > 0) {
                    tray_json["bed_temp"] = std::to_string(tray->bed_temp);
                }
                if (tray->nozzle_temp > 0) {
                    tray_json["nozzle_temp_max"] = std::to_string(tray->nozzle_temp);
                }
            } else {
                tray_json["tray_info_idx"]         = "";
                tray_json["tray_type"]             = "";
                tray_json["tray_color"]            = "00000000";
                tray_json["tray_slot_placeholder"] = "1";
            }

            tray_array.push_back(tray_json);
        }
        ams_unit["tray"] = tray_array;
        ams_array.push_back(ams_unit);
    }

    // Format as hex strings (matching BBL protocol)
    std::ostringstream ams_exist_ss;
    ams_exist_ss << std::hex << std::uppercase << ams_exist_bits;
    std::ostringstream tray_exist_ss;
    tray_exist_ss << std::hex << std::uppercase << tray_exist_bits;

    ams_json["ams"]             = ams_array;
    ams_json["ams_exist_bits"]  = ams_exist_ss.str();
    ams_json["tray_exist_bits"] = tray_exist_ss.str();
    return ams_json;
}

nlohmann::json SnapmakerFilamentSync::wrap_for_parse_json(const nlohmann::json& ams_payload)
{
    // This fork's MachineObject::parse_json() unwraps j["print"] (DeviceManager.cpp).
    nlohmann::json envelope = nlohmann::json::object();
    envelope["print"]       = ams_payload;
    return envelope;
}

std::string SnapmakerFilamentSync::to_screen_rgba(const std::string& slicer_hex)
{
    std::string value = slicer_hex;
    boost::trim(value);
    if (!value.empty() && value[0] == '#')
        value = value.substr(1);

    std::string hex;
    for (char c : value) {
        if (std::isxdigit(static_cast<unsigned char>(c)))
            hex.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }

    const std::string normalized = normalize_color_value(hex);
    if (normalized == "00000000" && hex != "000000")
        return "";
    return normalized;
}

} // namespace Slic3r
