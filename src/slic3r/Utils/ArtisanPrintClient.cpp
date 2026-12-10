#include "ArtisanPrintClient.hpp"

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <set>
#include <thread>

#include <boost/algorithm/string.hpp>
#include <boost/asio.hpp>
#include <boost/filesystem.hpp>

#include "Http.hpp"
#include "libslic3r/AppConfig.hpp"

namespace Slic3r {
namespace Artisan {

namespace {

std::string trim_copy(const std::string &s)
{
    return boost::algorithm::trim_copy(s);
}

bool has_scheme(const std::string &s)
{
    return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
}

std::string join_url(const std::string &base, const std::string &path)
{
    if (base.empty())
        return path;
    if (path.empty())
        return base;
    if (base.back() == '/' && path.front() == '/')
        return base + path.substr(1);
    if (base.back() != '/' && path.front() != '/')
        return base + "/" + path;
    return base + path;
}

std::string json_str(const nlohmann::json &j, const char *key, const std::string &def = {})
{
    auto it = j.find(key);
    if (it == j.end() || it->is_null())
        return def;
    return it->is_string() ? it->get<std::string>() : def;
}

} // namespace

bool PrintClient::device_from_host(const std::string &host_in, Device &device)
{
    std::string host = trim_copy(host_in);
    if (host.empty())
        return false;

    std::string scheme = "http://";
    if (has_scheme(host)) {
        const size_t pos = host.find("://");
        scheme = host.substr(0, pos + 3);
        host.erase(0, pos + 3);
    }
    while (!host.empty() && host.back() == '/')
        host.pop_back();
    const size_t slash = host.find('/');
    if (slash != std::string::npos)
        host = host.substr(0, slash);

    int port = 0;
    if (!host.empty() && host.front() == '[') {
        const size_t close = host.find(']');
        if (close == std::string::npos)
            return false;
        const std::string ip = host.substr(1, close - 1);
        if (close + 1 < host.size() && host[close + 1] == ':')
            port = std::atoi(host.c_str() + close + 2);
        device.ip = ip;
    } else {
        const size_t colon = host.rfind(':');
        if (colon != std::string::npos && host.find(':') == colon) {
            port = std::atoi(host.c_str() + colon + 1);
            host.erase(colon);
        }
        device.ip = host;
    }
    if (device.ip.empty())
        return false;
    device.port = port > 0 ? port : 80;
    return true;
}

std::string PrintClient::base_url(const Device &device)
{
    const bool ipv6 = device.ip.find(':') != std::string::npos;
    return "http://" + (ipv6 ? "[" + device.ip + "]" : device.ip) + ":" + std::to_string(device.port);
}

std::string PrintClient::url(const Device &device, const std::string &path)
{
    return join_url(base_url(device), path);
}

PrintClient::Response PrintClient::perform(Http &&http)
{
    Response response;
    http.on_complete([&response](std::string body, unsigned status) {
              response.status = (int)status;
              response.body   = std::move(body);
          })
        .on_error([&response](std::string body, std::string error, unsigned status) {
            response.status          = (int)status;
            response.body            = std::move(body);
            response.transport_error = std::move(error);
        });
    try {
        http.perform_sync();
    } catch (const std::exception &e) {
        if (response.transport_error.empty())
            response.transport_error = e.what();
    } catch (...) {
        if (response.transport_error.empty())
            response.transport_error = "HTTP request failed";
    }
    return response;
}

HttpError PrintClient::to_error(HttpPhase phase, const Response &r)
{
    if (r.status >= 200 && r.status < 300 && r.transport_error.empty())
        return HttpError{};
    return parse_http_error(phase, r.status, r.body, r.transport_error);
}

HttpError PrintClient::fetch_info(const Device &device, Info &info)
{
    auto http = Http::get(url(device, "server/info"));
    http.header("X-Api-Key", device.api_key)
        .timeout_connect(3)
        .timeout_max(8);
    Response r = perform(std::move(http));
    HttpError err = to_error(HttpPhase::Info, r);
    if (!err.ok())
        return err;
    try {
        info = parse_server_info(nlohmann::json::parse(r.body));
    } catch (...) {
        err.code = HttpErrorCode::Server;
        err.http_status = r.status;
        err.body = r.body;
    }
    return err;
}

HttpError PrintClient::check_key(const Device &device)
{
    if (device.api_key.empty())
        return HttpError{HttpErrorCode::Auth, 401, "API key is empty", {}};

    auto http = Http::get(url(device, "server/notify/config"));
    http.header("X-Api-Key", device.api_key)
        .timeout_connect(3)
        .timeout_max(6);
    Response r = perform(std::move(http));
    if (r.status >= 200 && r.status < 300 && r.transport_error.empty())
        return HttpError{};
    if (r.status == 404 && r.transport_error.empty()) {
        // Older screens without the notify surface: fall back to the harmless M115
        // probe. It is a control request, so never use it as the primary probe.
        auto legacy = Http::post(url(device, "printer/gcode/script"));
        legacy.header("X-Api-Key", device.api_key)
            .header("Content-Type", "application/json")
            .set_post_body(nlohmann::json{{"script", "M115"}}.dump())
            .timeout_connect(3)
            .timeout_max(6);
        Response lr = perform(std::move(legacy));
        return to_error(HttpPhase::Key, lr);
    }
    return to_error(HttpPhase::Key, r);
}

HttpError PrintClient::probe(Device &device, Info &info)
{
    std::vector<int> ports;
    if (device.port > 0)
        ports.push_back(device.port);
    for (int p : {80, 8080}) {
        if (std::find(ports.begin(), ports.end(), p) == ports.end())
            ports.push_back(p);
    }

    HttpError last{HttpErrorCode::Network, 0, "unreachable", {}};
    for (int port : ports) {
        Device candidate = device;
        candidate.port   = port;
        Info candidate_info;
        HttpError err = fetch_info(candidate, candidate_info);
        if (!err.ok()) {
            last = err;
            continue;
        }
        err = check_key(candidate);
        if (!err.ok()) {
            // Key/remote errors are definitive; network errors may be a wrong port.
            if (err.code == HttpErrorCode::Auth || err.code == HttpErrorCode::RemoteOff ||
                err.code == HttpErrorCode::EmergencyStop)
                return err;
            last = err;
            continue;
        }
        device = candidate;
        info   = candidate_info;
        return HttpError{};
    }
    return last;
}

HttpError PrintClient::fetch_status(const Device &device, Status &status)
{
    auto http = Http::get(url(device,
        "printer/objects/query?print_stats&virtual_sdcard&print_task_config&filament_detect"));
    http.header("X-Api-Key", device.api_key)
        .timeout_connect(3)
        .timeout_max(8);
    Response r = perform(std::move(http));
    BOOST_LOG_TRIVIAL(warning) << "Artisan status HTTP " << r.status << " body=" << r.body;
    HttpError err = to_error(HttpPhase::Status, r);
    if (!err.ok())
        return err;
    try {
        status = parse_status(nlohmann::json::parse(r.body));
    } catch (...) {
        err.code = HttpErrorCode::Server;
        err.body = r.body;
    }
    return err;
}

HttpError PrintClient::upload(const Device &device,
                              const std::string &local_path,
                              const std::string &upload_name,
                              UploadProgressFn progress,
                              std::atomic_bool *cancel,
                              std::string &stored_name)
{
    stored_name = upload_name;
    try {
        auto http = Http::post(url(device, "server/files/upload"));
        http.header("X-Api-Key", device.api_key)
            .timeout_connect(5)
            .timeout_max(1800)
            .form_add("print", "false")
            .form_add("path", "")
            .form_add_file("file", local_path, upload_name)
            .on_progress([&progress, cancel](Http::Progress p, bool &c) {
                if (cancel != nullptr && cancel->load())
                    c = true;
                if (progress)
                    progress(p.ulnow, p.ultotal);
            });
        Response r = perform(std::move(http));
        BOOST_LOG_TRIVIAL(warning) << "Artisan upload HTTP " << r.status
                                << " file=" << upload_name << " body=" << r.body;
        HttpError err = to_error(HttpPhase::Upload, r);
        if (!err.ok())
            return err;
        try {
            auto body = nlohmann::json::parse(r.body);
            const std::string returned = json_str(body, "filename");
            if (!returned.empty())
                stored_name = returned;
        } catch (...) {
            // Old screen: no body filename; the caller provided a unique name.
        }
        return HttpError{};
    } catch (const std::exception &e) {
        return HttpError{HttpErrorCode::Network, 0, e.what(), {}};
    }
}

HttpError PrintClient::start(const Device &device,
                             const std::string &filename,
                             int plate,
                             bool leveling,
                             std::string &result,
                             std::string &stored_name,
                             bool &leveling_accepted)
{
    result.clear();
    stored_name = filename;
    leveling_accepted = false;
    try {
        auto http = Http::post(url(device, "printer/print/start"));
        http.header("X-Api-Key", device.api_key)
            .header("Content-Type", "application/json")
            .set_post_body(build_start_body(filename, plate, leveling))
            .timeout_connect(5)
            .timeout_max(40);
        Response r = perform(std::move(http));
        BOOST_LOG_TRIVIAL(warning) << "Artisan print/start HTTP " << r.status
                                << " body=" << r.body;
        HttpError err = to_error(HttpPhase::Start, r);
        if (!err.ok())
            return err;
        try {
            auto body = nlohmann::json::parse(r.body);
            result = json_str(body, "result", "ok");
            const std::string returned = json_str(body, "filename");
            if (!returned.empty())
                stored_name = returned;
            leveling_accepted = body.value("leveling", false);
        } catch (...) {
            result = "ok";
        }
        return HttpError{};
    } catch (const std::exception &e) {
        return HttpError{HttpErrorCode::Network, 0, e.what(), {}};
    }
}

HttpError PrintClient::get_extruder_map(const Device &device, bool &supported, int &map_type)
{
    supported = false;
    map_type  = 0;
    auto http = Http::get(url(device, "server/extruder_map"));
    http.header("X-Api-Key", device.api_key)
        .timeout_connect(3)
        .timeout_max(8);
    Response r = perform(std::move(http));
    HttpError err = to_error(HttpPhase::ExtruderMap, r);
    if (!err.ok())
        return err;
    try {
        auto body = nlohmann::json::parse(r.body);
        supported = body.value("supported", false);
        map_type  = body.value("map_type", 0);
        return HttpError{};
    } catch (...) {
        err.code = HttpErrorCode::Server;
        err.body = r.body;
        return err;
    }
}

HttpError PrintClient::set_extruder_map(const Device &device, int map_type)
{
    auto http = Http::post(url(device, "server/extruder_map"));
    http.header("X-Api-Key", device.api_key)
        .header("Content-Type", "application/json")
        .set_post_body(nlohmann::json{{"map_type", map_type}}.dump())
        .timeout_connect(3)
        .timeout_max(10);
    Response r = perform(std::move(http));
    return to_error(HttpPhase::ExtruderMap, r);
}

std::vector<Device> discover_devices(int timeout_ms)
{
    using boost::asio::ip::udp;
    std::vector<Device> devices;
    try {
        boost::asio::io_context io;
        udp::socket socket(io);
        socket.open(udp::v4());
        socket.set_option(udp::socket::broadcast(true));
        socket.bind(udp::endpoint(udp::v4(), 0));

        const std::string request = "discover";
        socket.send_to(boost::asio::buffer(request), udp::endpoint(boost::asio::ip::address_v4::broadcast(), 20054));

        std::set<std::string> seen;
        char buffer[1024];
        // Use a synchronous receive loop with select() semantics via non-blocking mode.
        socket.non_blocking(true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            udp::endpoint sender;
            boost::system::error_code ec;
            const size_t n = socket.receive_from(boost::asio::buffer(buffer), sender, 0, ec);
            if (ec == boost::asio::error::would_block || ec == boost::asio::error::try_again) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            if (ec)
                break;
            const std::string payload(buffer, n);
            auto dev = parse_discovery_response(payload, sender.address().to_string());
            if (dev && seen.insert(dev->ip).second)
                devices.push_back(*dev);
        }
        socket.close();
    } catch (...) {
        // Discovery is best-effort; manual IP remains available.
    }
    return devices;
}

} // namespace Artisan
} // namespace Slic3r
