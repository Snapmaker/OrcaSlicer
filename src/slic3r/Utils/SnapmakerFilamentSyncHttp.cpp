#include "SnapmakerFilamentSync.hpp"

#include <boost/log/trivial.hpp>

#include "Http.hpp"

namespace Slic3r {

// ---- HTTP -----------------------------------------------------------------------------
//
// The request shapes are upstream's (SnapmakerPrinterAgent::fetch_filament_info /
// MoonrakerPrinterAgent::fetch_device_info / send_gcode). Addressing by (base_url, api_key)
// keeps this independent of which PrintHost subclass the user connected through: the screen
// answers the same endpoints as Octo/Klipper and as Moonraker, and both authenticate with
// X-Api-Key.

namespace {

// Join a host ("printer.local:7125", possibly already carrying a scheme) with an endpoint
// path. Mirrors how PrintHost subclasses build their URLs.
std::string endpoint_url(const std::string& base_url, const std::string& path)
{
    std::string base = base_url;
    while (!base.empty() && base.back() == '/')
        base.pop_back();
    if (base.empty())
        return {};

    if (base.compare(0, 7, "http://") != 0 && base.compare(0, 8, "https://") != 0)
        base = "http://" + base;

    return base + "/" + path;
}

// Only the control endpoints check the key: measured against the A400 screen, /server/info
// and /printer/objects/query answer 200 with no key at all, while POST /server/filament_color
// returns 401 without a matching one. So reads stay keyless (a stale key in the preset can
// never break them) and the key is attached only where it is enforced.
void set_request_headers(Http& http, const std::string& api_key, bool authenticated)
{
    http.header("Accept", "application/json");
    if (authenticated && !api_key.empty())
        http.header("X-Api-Key", api_key);
}

} // anonymous namespace

bool SnapmakerFilamentSync::http_get_body(const std::string& url, const std::string& api_key,
                                          std::string& body, std::string& error)
{
    auto http = Http::get(url);
    set_request_headers(http, api_key, /*authenticated=*/false);

    bool success = false;
    error.clear();

    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string response_body, unsigned status) {
            if (status == 200) {
                body    = std::move(response_body);
                success = true;
            } else {
                error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string, std::string err, unsigned status) {
            error = err;
            if (status > 0)
                error += " (HTTP " + std::to_string(status) + ")";
        })
        .perform_sync();

    if (!success && error.empty())
        error = "Connection failed";
    return success;
}

bool SnapmakerFilamentSync::fetch_filament_slots(const std::string& base_url, const std::string& api_key,
                                                 std::vector<SnapmakerFilamentSlot>& out,
                                                 std::string* error)
{
    out.clear();

    const std::string url = endpoint_url(base_url, "printer/objects/query?print_task_config&filament_detect");
    if (url.empty()) {
        if (error) *error = "No printer address configured";
        return false;
    }

    std::string body;
    std::string http_error;
    if (!http_get_body(url, api_key, body, http_error)) {
        if (error) *error = http_error;
        BOOST_LOG_TRIVIAL(warning) << "[SnapmakerFilamentSync] filament query failed: " << http_error;
        return false;
    }

    std::string parse_error;
    if (!parse_filament_query(body, out, &parse_error)) {
        if (error) *error = parse_error;
        BOOST_LOG_TRIVIAL(warning) << "[SnapmakerFilamentSync] filament parse failed: " << parse_error;
        return false;
    }

    return true;
}

bool SnapmakerFilamentSync::fetch_nozzle_info(const std::string& base_url, const std::string& api_key,
                                              std::vector<std::string>& nozzles,
                                              std::string& device_name,
                                              std::string* error)
{
    nozzles.clear();
    device_name.clear();

    const std::string url = endpoint_url(base_url, "server/info");
    if (url.empty()) {
        if (error) *error = "No printer address configured";
        return false;
    }

    std::string body;
    std::string http_error;
    if (!http_get_body(url, api_key, body, http_error)) {
        if (error) *error = http_error;
        BOOST_LOG_TRIVIAL(warning) << "[SnapmakerFilamentSync] /server/info failed: " << http_error;
        return false;
    }

    std::string parse_error;
    if (!parse_server_info(body, nozzles, device_name, &parse_error)) {
        if (error) *error = parse_error;
        BOOST_LOG_TRIVIAL(warning) << "[SnapmakerFilamentSync] /server/info parse failed: " << parse_error;
        return false;
    }

    return true;
}

bool SnapmakerFilamentSync::write_slot_color(const std::string& base_url, const std::string& api_key,
                                             int slot, const std::string& rgba)
{
    if (slot < 0 || rgba.size() != 8)
        return false;

    const std::string url = endpoint_url(base_url, "server/filament_color");
    if (url.empty())
        return false;

    nlohmann::json payload;
    payload["slot"] = slot;
    payload["rgba"] = rgba;

    auto http = Http::post(url);
    set_request_headers(http, api_key, /*authenticated=*/true);

    bool        success = false;
    std::string http_error;

    http.header("Content-Type", "application/json")
        .set_post_body(payload.dump())
        .timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string, unsigned status) { success = (status == 200); })
        .on_error([&](std::string, std::string err, unsigned status) {
            http_error = err;
            if (status > 0)
                http_error += " (HTTP " + std::to_string(status) + ")";
        })
        .perform_sync();

    if (!success) {
        BOOST_LOG_TRIVIAL(warning) << "[SnapmakerFilamentSync] colour write-back failed for slot "
                                   << slot << ": " << http_error;
    }
    return success;
}

} // namespace Slic3r
