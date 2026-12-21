#include "ArtisanPrintProtocol.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>

#include <boost/algorithm/string.hpp>

namespace Slic3r {
namespace Artisan {

namespace {

std::string trim_copy(const std::string &s)
{
    return boost::algorithm::trim_copy(s);
}

std::string lower_copy(const std::string &s)
{
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return out;
}

bool parse_hex_byte(const std::string &s, size_t pos, int &out)
{
    if (pos + 2 > s.size())
        return false;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    const int hi = hex(s[pos]);
    const int lo = hex(s[pos + 1]);
    if (hi < 0 || lo < 0)
        return false;
    out = hi * 16 + lo;
    return true;
}

bool parse_rgb(const std::string &color, int &r, int &g, int &b)
{
    std::string s = trim_copy(color);
    if (!s.empty() && s.front() == '#')
        s.erase(s.begin());
    if (s.size() != 6 && s.size() != 8)
        return false;
    return parse_hex_byte(s, 0, r) && parse_hex_byte(s, 2, g) && parse_hex_byte(s, 4, b);
}

std::string json_string(const nlohmann::json &j, const char *key, const std::string &def = {})
{
    if (!j.is_object())
        return def;
    auto it = j.find(key);
    if (it == j.end() || it->is_null())
        return def;
    if (it->is_string())
        return it->get<std::string>();
    if (it->is_number())
        return it->dump();
    return def;
}

bool json_bool(const nlohmann::json &j, const char *key, bool def = false)
{
    if (!j.is_object())
        return def;
    auto it = j.find(key);
    if (it == j.end() || it->is_null())
        return def;
    if (it->is_boolean())
        return it->get<bool>();
    if (it->is_number())
        return it->get<double>() != 0.0;
    return def;
}

float json_float(const nlohmann::json &j, const char *key, float def = 0.f)
{
    if (!j.is_object())
        return def;
    auto it = j.find(key);
    if (it == j.end() || it->is_null())
        return def;
    if (it->is_number())
        return (float)it->get<double>();
    return def;
}

int json_int(const nlohmann::json &j, const char *key, int def = 0)
{
    if (!j.is_object())
        return def;
    auto it = j.find(key);
    if (it == j.end() || it->is_null())
        return def;
    if (it->is_number())
        return (int)it->get<double>();
    return def;
}

std::string array_string(const nlohmann::json &j, size_t index, const std::string &def = {})
{
    if (!j.is_array() || index >= j.size() || j[index].is_null())
        return def;
    if (j[index].is_string())
        return j[index].get<std::string>();
    return def;
}

bool array_bool(const nlohmann::json &j, size_t index, bool def = false)
{
    if (!j.is_array() || index >= j.size() || j[index].is_null())
        return def;
    if (j[index].is_boolean())
        return j[index].get<bool>();
    if (j[index].is_number())
        return j[index].get<double>() != 0.0;
    return def;
}

} // namespace

std::string Device::display_model() const
{
    if (model.empty())
        return "Snapmaker Artisan";
    return model;
}

std::optional<Device> parse_discovery_response(const std::string &payload, const std::string &source_ip)
{
    const std::string text = trim_copy(payload);
    const size_t at = text.find('@');
    if (at == std::string::npos)
        return std::nullopt;

    Device dev;
    dev.name = trim_copy(text.substr(0, at));
    if (dev.name.empty())
        dev.name = "Artisan";

    const size_t ip_end = text.find('|', at + 1);
    const std::string ip = trim_copy(text.substr(at + 1, ip_end == std::string::npos ? std::string::npos : ip_end - at - 1));
    dev.ip = ip.empty() ? source_ip : ip;
    if (dev.ip.empty())
        return std::nullopt;

    const std::string model_key = "|model:";
    const size_t model_pos = text.find(model_key, at + 1);
    if (model_pos != std::string::npos) {
        const size_t start = model_pos + model_key.size();
        const size_t end   = text.find('|', start);
        dev.model = trim_copy(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
    }
    if (dev.model.empty())
        dev.model = "Snapmaker Artisan";
    dev.online = true;
    return dev;
}

Info parse_server_info(const nlohmann::json &j)
{
    Info info;
    if (!j.is_object())
        return info;

    // Moonraker wraps GET /server/info as {"result": {...}}; accept both the
    // wrapped and the unwrapped form so capabilities are never silently lost.
    const nlohmann::json *root = &j;
    nlohmann::json holder;
    if (j.contains("result") && j["result"].is_object()) {
        holder = j["result"];
        root   = &holder;
    }
    if (!root->is_object())
        return info;

    info.machine_name    = json_string(*root, "machine_name", json_string(*root, "hostname"));
    info.fw_version      = json_string(*root, "fw_version");
    info.app_version     = json_string(*root, "app_version");
    info.machine_mode    = json_string(*root, "machine_mode");
    info.emergency_stop  = json_bool(*root, "emergency_stop");
    info.capabilities.orca_3mf          = json_bool(*root, "orca_3mf");
    info.capabilities.plate_start       = json_bool(*root, "plate_start");
    info.capabilities.preprint_leveling = json_bool(*root, "preprint_leveling");
    info.capabilities.extruder_map      = json_bool(*root, "extruder_map");
    info.capabilities.min_orca_version  = json_string(*root, "min_orca_version");

    auto dia = root->find("nozzle_diameter");
    if (dia != root->end() && dia->is_array()) {
        for (const auto &v : *dia) {
            if (v.is_number())
                info.nozzle_diameters.push_back((float)v.get<double>());
        }
    }
    return info;
}

Status parse_status(const nlohmann::json &j)
{
    Status out;
    const nlohmann::json *root = &j;
    nlohmann::json holder;
    if (j.is_object() && j.contains("result") && j["result"].is_object()) {
        holder = j["result"];
        root   = &holder;
    }
    const nlohmann::json *status = root;
    if (root->is_object() && root->contains("status") && (*root)["status"].is_object())
        status = &(*root)["status"];

    if (!status->is_object())
        return out;

    out.emergency = json_bool(*status, "emergency_stop") || json_bool(*status, "emergency");
    if (status->contains("print_stats") && (*status)["print_stats"].is_object()) {
        const auto &ps = (*status)["print_stats"];
        out.state          = json_string(ps, "state");
        out.filename       = json_string(ps, "filename");
        out.print_duration = json_float(ps, "print_duration");
        out.total_duration = json_float(ps, "total_duration");
        out.current_layer  = json_int(ps, "current_layer", -1);
        out.total_layer    = json_int(ps, "total_layer", -1);
        out.machine_status = json_int(ps, "machine_status", 0);
    }
    if (status->contains("virtual_sdcard") && (*status)["virtual_sdcard"].is_object())
        out.progress = json_float((*status)["virtual_sdcard"], "progress");

    // The screen exposes the real preprint/leveling chain state. Do not infer
    // it from heater targets: manual preheat is not a job state.
    bool preprint_leveling = false;
    if (status->contains("print_stats") && (*status)["print_stats"].is_object())
        preprint_leveling = json_bool((*status)["print_stats"], "preprint_leveling", false);
    if (preprint_leveling) {
        out.state = "leveling";
        out.progress = 0.f;
    } else if (out.state.empty() || out.state == "standby") {
        // A400 maps calibration states to Moonraker standby; the raw
        // MachineOperationStatus keeps them distinct so they are never idle.
        switch (out.machine_status) {
        case 31: // XY_CALIBRATING
        case 32: // XY_CALIBRATING_PRINTING
        case 33: // AUTO_BEDLEVEL
        case 34: // MANUAL_BEDLEVEL
        case 35: // AUTO_BED_DETECTION
        case 36: // MANUAL_BED_DETECTION
        case 37: // PROBE_SENSOR_CALIBRATION
        case 63: // LASER_CALI_START
        case 64: // LASER_DETECT_PLATFORM_POSITION
        case 65: // LASER_CAMERA_CAPTURE
        case 66: // LASER_DETECT_FOCAL_LENGTH
        case 67: // LASER_DETECT_4AXIS_CENTER_POSITION
        case 95: // CNC_CALIBRATING
        case 127: // APP_UPGRADE
        case 128: // MODULE_UPGRADE
            out.state = "calibrating";
            out.progress = 0.f;
            break;
        default:
            break;
        }
    }

    if (status->contains("print_task_config") && (*status)["print_task_config"].is_object()) {
        const auto &cfg = (*status)["print_task_config"];
        const auto types = cfg.find("filament_type");
        const auto exist = cfg.find("filament_exist");
        const auto colors = cfg.find("filament_color_rgba");
        const auto vendors = cfg.find("filament_vendor");
        size_t count = 0;
        if (types != cfg.end() && types->is_array()) count = types->size();
        if (exist != cfg.end() && exist->is_array()) count = std::max(count, exist->size());
        if (colors != cfg.end() && colors->is_array()) count = std::max(count, colors->size());
        count = std::min<size_t>(count, 2);
        for (size_t i = 0; i < count; ++i) {
            Slot slot;
            slot.type    = types != cfg.end() ? array_string(*types, i, "UNKNOWN") : "UNKNOWN";
            slot.present = exist != cfg.end() ? array_bool(*exist, i, false) : false;
            slot.color   = colors != cfg.end() ? normalize_color(array_string(*colors, i, "FFFFFFFF")) : "FFFFFFFF";
            slot.vendor  = vendors != cfg.end() ? array_string(*vendors, i) : "";
            out.slots.push_back(std::move(slot));
        }
    }
    return out;
}

std::string normalize_color(const std::string &color)
{
    std::string s = trim_copy(color);
    if (!s.empty() && s.front() == '#')
        s.erase(s.begin());
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::toupper(c); });
    if (s.size() == 6)
        return s + "FF";
    if (s.size() == 8)
        return s;
    return "FFFFFFFF";
}

bool colors_close(const std::string &a, const std::string &b, int max_distance)
{
    const std::string na = normalize_color(a);
    const std::string nb = normalize_color(b);
    if (na == "FFFFFFFF" || nb == "FFFFFFFF")
        return true;
    int r1 = 0, g1 = 0, b1 = 0, r2 = 0, g2 = 0, b2 = 0;
    if (!parse_rgb(na, r1, g1, b1) || !parse_rgb(nb, r2, g2, b2))
        return true;
    const int dr = r1 - r2;
    const int dg = g1 - g2;
    const int db = b1 - b2;
    return std::sqrt((double)(dr * dr + dg * dg + db * db)) <= (double)max_distance;
}

bool types_compatible(const std::string &a, const std::string &b)
{
    const std::string la = lower_copy(trim_copy(a));
    const std::string lb = lower_copy(trim_copy(b));
    if (la.empty() || lb.empty() || la == "unknown" || lb == "unknown")
        return true;
    return la.find(lb) != std::string::npos || lb.find(la) != std::string::npos;
}

SlotMatch match_slot(const Slot &slot, const FilamentUse &wanted, float device_diameter, float file_diameter)
{
    SlotMatch match;
    match.present     = slot.present;
    match.type_ok     = types_compatible(slot.type, wanted.type);
    match.color_known = slot.color_known() && normalize_color(wanted.color) != "FFFFFFFF";
    match.color_ok    = !match.color_known || colors_close(slot.color, wanted.color);
    const bool dia_declared = device_diameter > 0.f && file_diameter > 0.f;
    match.diameter_ok = !dia_declared || std::abs(device_diameter - file_diameter) <= 0.01f;
    return match;
}

nlohmann::json build_start_payload(const std::string &filename, int plate, bool leveling)
{
    nlohmann::json body;
    body["filename"] = filename;
    if (plate > 0)
        body["plate"] = plate;
    body["leveling"] = leveling;
    return body;
}

std::string build_start_body(const std::string &filename, int plate, bool leveling)
{
    return build_start_payload(filename, plate, leveling).dump();
}

HttpError parse_http_error(HttpPhase phase, int http_status, const std::string &body, const std::string &transport_error)
{
    HttpError err;
    err.http_status = http_status;
    err.body        = body;

    if (!transport_error.empty()) {
        err.code = lower_copy(transport_error).find("timeout") != std::string::npos
                       ? HttpErrorCode::Timeout
                       : HttpErrorCode::Network;
        err.reason = transport_error;
        return err;
    }
    if (http_status == 0) {
        err.code = HttpErrorCode::Network;
        return err;
    }
    if (http_status == 401) {
        err.code = HttpErrorCode::Auth;
        return err;
    }
    if (http_status == 503) {
        const std::string lower = lower_copy(body);
        err.code = lower.find("emergency") != std::string::npos ? HttpErrorCode::EmergencyStop
                                                                 : HttpErrorCode::RemoteOff;
        return err;
    }

    const std::string lower = lower_copy(body);
    auto contains = [&lower](const char *needle) { return lower.find(needle) != std::string::npos; };

    if (http_status == 409) {
        if (contains("leveling active") || contains("leveling"))
            err.code = HttpErrorCode::LevelingActive;
        else if (contains("invalid plate"))
            err.code = HttpErrorCode::InvalidPlate;
        else if (contains("3mf unsupported"))
            err.code = HttpErrorCode::Unsupported3mf;
        else if (contains("wrong printer model"))
            err.code = HttpErrorCode::WrongPrinterModel;
        else if (contains("gcode parse failed"))
            err.code = HttpErrorCode::ParseFailed;
        else if (contains("invalid file"))
            err.code = HttpErrorCode::InvalidFile;
        else if (contains("not homed"))
            err.code = HttpErrorCode::NotHomed;
        else if (contains("emergency"))
            err.code = HttpErrorCode::EmergencyStop;
        else if (phase == HttpPhase::ExtruderMap && contains("unsupported"))
            err.code = HttpErrorCode::MapUnsupported;
        else if (phase == HttpPhase::ExtruderMap && contains("busy"))
            err.code = HttpErrorCode::MapBusy;
        else if (phase == HttpPhase::ExtruderMap)
            err.code = HttpErrorCode::MapUnsupported;
        else
            err.code = HttpErrorCode::Busy;
        err.reason = body;
        return err;
    }
    if (http_status >= 500) {
        err.code = HttpErrorCode::Server;
        return err;
    }
    err.code = HttpErrorCode::Unknown;
    return err;
}

std::string format_duration(double seconds)
{
    if (!(seconds > 0.0))
        return "—";
    const int total = (int)std::lround(seconds);
    const int h     = total / 3600;
    const int m     = (total % 3600) / 60;
    const int s     = total % 60;
    char buf[64];
    if (h > 0)
        std::snprintf(buf, sizeof(buf), "%dh %02dm", h, m);
    else if (m > 0)
        std::snprintf(buf, sizeof(buf), "%dm %02ds", m, s);
    else
        std::snprintf(buf, sizeof(buf), "%ds", s);
    return buf;
}

std::string format_weight(double grams)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f g", grams);
    return buf;
}

std::string device_to_json(const Device &device)
{
    nlohmann::json j;
    j["name"]    = device.name;
    j["ip"]      = device.ip;
    j["model"]   = device.model;
    j["api_key"] = device.api_key;
    j["port"]     = device.port;
    j["leveling"] = device.leveling;
    return j.dump();
}

Device device_from_json(const nlohmann::json &j)
{
    Device device;
    device.name    = json_string(j, "name");
    device.ip      = json_string(j, "ip");
    device.model   = json_string(j, "model");
    device.api_key = json_string(j, "api_key");
    device.port     = json_int(j, "port", 80);
    device.leveling = json_bool(j, "leveling", false);
    return device;
}

} // namespace Artisan
} // namespace Slic3r
