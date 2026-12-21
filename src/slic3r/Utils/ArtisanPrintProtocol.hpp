#ifndef slic3r_ArtisanPrintProtocol_hpp_
#define slic3r_ArtisanPrintProtocol_hpp_

#include <array>
#include <optional>
#include <string>
#include <vector>
#include <cstdint>

#include "nlohmann/json.hpp"

namespace Slic3r {
namespace Artisan {

// Discovery reply: "{machineName}@{ip}|model:Snapmaker Artisan|SACP:1"
struct Device
{
    std::string name;
    std::string ip;
    std::string model;
    std::string api_key;
    int         port { 80 };
    bool        online { false };
    bool        leveling { false };

    std::string display_model() const;
    bool        same_endpoint(const Device &other) const { return ip == other.ip && port == other.port; }
};

struct Capabilities
{
    bool        orca_3mf { false };
    bool        plate_start { false };
    bool        preprint_leveling { false };
    bool        extruder_map { false };
    std::string min_orca_version;
};

struct Info
{
    std::string  machine_name;
    std::string  fw_version;
    std::string  app_version;
    std::string  machine_mode;
    bool         emergency_stop { false };
    Capabilities capabilities;
    std::vector<float> nozzle_diameters;
};

struct Slot
{
    std::string type;
    // Normalized uppercase RRGGBBAA; FFFFFFFF means "no color / unknown".
    std::string color;
    bool        present { false };
    std::string vendor;

    bool color_known() const { return !color.empty() && color != "FFFFFFFF"; }
    bool type_known() const { return !type.empty() && type != "UNKNOWN"; }
};

struct Status
{
    std::string state; // standby / printing / paused / complete / error
    float       progress { 0.f };
    std::string filename;
    int         current_layer { -1 };
    int         total_layer { -1 };
    int         machine_status { 0 }; // raw A400 MachineOperationStatus
    float       print_duration { 0.f };
    float       total_duration { 0.f };
    bool        emergency { false };
    std::vector<Slot> slots;

    bool busy() const
    {
        return state == "printing" || state == "paused" || state == "leveling" ||
               state == "calibrating" || emergency;
    }
    // Only explicitly idle states are idle. Unknown/empty states must not be
    // treated as ready to receive a print.
    bool idle() const
    {
        return !busy() && !emergency &&
               (state == "standby" || state == "complete");
    }
};

struct FilamentUse
{
    int         extruder { 0 };
    std::string type;
    std::string color;
    double      grams { 0.0 };
};

struct PlateInfo
{
    int                      index { 0 }; // 1-based plater_id / UI plate number
    std::string              name;
    bool                     sliced { false };
    double                   seconds { 0.0 };
    double                   grams { 0.0 };
    std::vector<FilamentUse> filaments;
};

enum class HttpPhase { Key, Info, Status, Upload, Start, ExtruderMap };
enum class HttpErrorCode {
    None,
    Auth,
    RemoteOff,
    EmergencyStop,
    Busy,
    NotHomed,
    LevelingActive,
    InvalidFile,
    InvalidPlate,
    Unsupported3mf,
    WrongPrinterModel,
    ParseFailed,
    MapUnsupported,
    MapBusy,
    Timeout,
    Network,
    Server,
    Unknown,
};

struct HttpError
{
    HttpErrorCode code { HttpErrorCode::None };
    int           http_status { 0 };
    std::string   reason; // screen-provided reason, e.g. "invalid plate 2"
    std::string   body;

    bool ok() const { return code == HttpErrorCode::None; }
};

// ---- pure parsing / formatting (unit-tested, no network / no UI) ----
std::optional<Device> parse_discovery_response(const std::string &payload, const std::string &source_ip = {});
Info                  parse_server_info(const nlohmann::json &json);
Status                parse_status(const nlohmann::json &json);
std::string           normalize_color(const std::string &color);
bool                  colors_close(const std::string &a, const std::string &b, int max_distance = 30);
bool                  types_compatible(const std::string &a, const std::string &b);

struct SlotMatch
{
    bool        present { false };
    bool        type_ok { false };
    bool        color_ok { false };
    bool        diameter_ok { false };
    bool        color_known { false };

    bool hard_blocked() const { return !present || !type_ok || !diameter_ok; }
};

SlotMatch match_slot(const Slot &slot, const FilamentUse &wanted, float device_diameter, float file_diameter);

nlohmann::json build_start_payload(const std::string &filename, int plate, bool leveling);
std::string    build_start_body(const std::string &filename, int plate, bool leveling);

HttpError parse_http_error(HttpPhase phase, int http_status, const std::string &body, const std::string &transport_error = {});

std::string format_duration(double seconds);
std::string format_weight(double grams);

std::string device_to_json(const Device &device);
Device      device_from_json(const nlohmann::json &json);

} // namespace Artisan
} // namespace Slic3r

#endif // slic3r_ArtisanPrintProtocol_hpp_
