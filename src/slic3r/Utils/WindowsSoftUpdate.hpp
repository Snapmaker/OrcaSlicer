#pragma once

#ifdef _WIN32

#include <string>
#include <boost/filesystem/path.hpp>

namespace Slic3r {

// True when Uninstall.exe sits next to the running executable (installed build).
bool is_windows_installed_build();

// %LOCALAPPDATA%\snapmaker_Orca\updates
boost::filesystem::path windows_updates_dir();
bool ensure_windows_updates_dir(boost::system::error_code &ec);

// Prefer SHA-256 when non-empty; otherwise MD5. Expected digests are hex, case-insensitive.
// On failure, error_message is a short UI reason; expected/actual digests are written to
// BOOST_LOG and %LOCALAPPDATA%\snapmaker_Orca\updates\update.log.
bool verify_installer_hash(const boost::filesystem::path &file_path,
                           const std::string &expected_sha256,
                           const std::string &expected_md5,
                           std::string &error_message);

// Append a timestamped line to updates\update.log (best-effort).
void append_windows_update_log(const std::string &line);

// update.exe next to the running executable (install tree).
boost::filesystem::path bundled_update_exe_path();

// Copy bundled update.exe into updates dir (overwrite), then ShellExecuteEx it with
// the installer path. Returns false if launch failed (caller keeps main process alive).
bool launch_windows_soft_update(const boost::filesystem::path &installer_path,
                                std::string &error_message);

} // namespace Slic3r

#endif // _WIN32
