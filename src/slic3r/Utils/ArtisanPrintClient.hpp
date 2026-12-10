#ifndef slic3r_ArtisanPrintClient_hpp_
#define slic3r_ArtisanPrintClient_hpp_

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "ArtisanPrintProtocol.hpp"

namespace Slic3r {
class Http;
namespace Artisan {

// Synchronous HTTP client for the A400 screen's Moonraker-compatible surface.
// Call from a worker thread; all methods are blocking and UI-free.
class PrintClient
{
public:
    using UploadProgressFn = std::function<void(size_t uploaded, size_t total)>;

    // Normalizes print_host (host, host:port, http://host:port) into a Device.
    // Returns false when no usable host is present.
    static bool device_from_host(const std::string &host, Device &device);

    // Tries the device port then the 80/8080 fallback. On success fills info
    // and updates device.port.
    static HttpError probe(Device &device, Info &info);
    static HttpError fetch_info(const Device &device, Info &info);
    static HttpError check_key(const Device &device);
    static HttpError fetch_status(const Device &device, Status &status);

    static HttpError upload(const Device &device,
                            const std::string &local_path,
                            const std::string &upload_name,
                            UploadProgressFn progress,
                            std::atomic_bool *cancel,
                            std::string &stored_name);

    // result is "ok" or "homing"; both mean accepted.
    static HttpError start(const Device &device,
                           const std::string &filename,
                           int plate,
                           bool leveling,
                           std::string &result,
                           std::string &stored_name,
                           bool &leveling_accepted);

    static HttpError get_extruder_map(const Device &device, bool &supported, int &map_type);
    static HttpError set_extruder_map(const Device &device, int map_type);

    static std::string base_url(const Device &device);
    static std::string url(const Device &device, const std::string &path);

private:
    struct Response
    {
        int         status { 0 };
        std::string body;
        std::string transport_error;
    };

    static Response perform(Http &&http);
    static HttpError to_error(HttpPhase phase, const Response &response);
};

// UDP 20054 "discover" collector. Returns at most one entry per IP.
std::vector<Device> discover_devices(int timeout_ms = 900);

} // namespace Artisan
} // namespace Slic3r

#endif // slic3r_ArtisanPrintClient_hpp_
