#ifdef _WIN32

#include "WindowsSoftUpdate.hpp"

#include "libslic3r/Utils.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

namespace Slic3r {
namespace {

boost::filesystem::path exe_directory()
{
    wchar_t buffer[MAX_PATH] = {0};
    const DWORD len = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};
    return boost::filesystem::path(buffer).parent_path();
}

std::string normalize_hex_digest(std::string value)
{
    boost::algorithm::trim(value);
    boost::algorithm::to_lower(value);
    return value;
}

} // namespace

bool is_windows_installed_build()
{
    const auto dir = exe_directory();
    if (dir.empty())
        return false;
    return boost::filesystem::exists(dir / "Uninstall.exe");
}

boost::filesystem::path windows_updates_dir()
{
    wchar_t *local_app_data = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) || !local_app_data)
        return {};
    boost::filesystem::path path(local_app_data);
    CoTaskMemFree(local_app_data);
    return path / "snapmaker_Orca" / "updates";
}

bool ensure_windows_updates_dir(boost::system::error_code &ec)
{
    ec.clear();
    const auto dir = windows_updates_dir();
    if (dir.empty()) {
        ec = boost::system::errc::make_error_code(boost::system::errc::no_such_file_or_directory);
        return false;
    }
    boost::filesystem::create_directories(dir, ec);
    return !ec;
}

bool verify_installer_hash(const boost::filesystem::path &file_path,
                           const std::string &expected_sha256,
                           const std::string &expected_md5,
                           std::string &error_message)
{
    error_message.clear();
    const std::string want_sha = normalize_hex_digest(expected_sha256);
    const std::string want_md5 = normalize_hex_digest(expected_md5);

    if (want_sha.empty() && want_md5.empty()) {
        error_message = "missing file hash in update metadata";
        return false;
    }

    if (!want_sha.empty()) {
        std::string actual;
        if (!bbl_calc_sha256(file_path.string(), actual)) {
            error_message = "failed to compute SHA-256";
            return false;
        }
        if (normalize_hex_digest(actual) != want_sha) {
            error_message = "SHA-256 mismatch";
            return false;
        }
        return true;
    }

    std::string actual_md5;
    if (!bbl_calc_md5(file_path.string(), actual_md5)) {
        error_message = "failed to compute MD5";
        return false;
    }
    if (normalize_hex_digest(actual_md5) != want_md5) {
        error_message = "MD5 mismatch";
        return false;
    }
    return true;
}

boost::filesystem::path bundled_update_exe_path()
{
    const auto dir = exe_directory();
    if (dir.empty())
        return {};
    return dir / "update.exe";
}

bool launch_windows_soft_update(const boost::filesystem::path &installer_path,
                                std::string &error_message)
{
    error_message.clear();
    boost::system::error_code ec;
    if (!ensure_windows_updates_dir(ec)) {
        error_message = "cannot create updates directory";
        return false;
    }

    const auto src_update = bundled_update_exe_path();
    if (src_update.empty() || !boost::filesystem::exists(src_update)) {
        error_message = "bundled update.exe not found";
        return false;
    }

    const auto dst_update = windows_updates_dir() / "update.exe";
    boost::filesystem::copy_file(src_update, dst_update, boost::filesystem::copy_option::overwrite_if_exists, ec);
    if (ec) {
        error_message = "failed to copy update.exe: " + ec.message();
        return false;
    }

    const std::wstring updater = dst_update.wstring();
    const std::wstring package = installer_path.wstring();
    // Pass our PID so update.exe can wait until this process exits before
    // starting the installer (avoids NSIS exit code 7: files still in use).
    std::wstring params = L"\"" + package + L"\" " + std::to_wstring(GetCurrentProcessId());

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"open";
    sei.lpFile = updater.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        error_message = "ShellExecuteEx failed, GetLastError=" + std::to_string(GetLastError());
        return false;
    }
    if (sei.hProcess)
        CloseHandle(sei.hProcess);

    BOOST_LOG_TRIVIAL(info) << "launched soft update helper for " << installer_path.string();
    return true;
}

} // namespace Slic3r

#endif // _WIN32
