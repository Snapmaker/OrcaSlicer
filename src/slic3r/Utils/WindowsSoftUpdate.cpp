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
#include <cstdio>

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

void append_windows_update_log(const std::string &line)
{
    boost::system::error_code ec;
    if (!ensure_windows_updates_dir(ec))
        return;
    const auto log_path = windows_updates_dir() / "update.log";
    FILE *fp = nullptr;
    if (_wfopen_s(&fp, log_path.wstring().c_str(), L"a") != 0 || !fp)
        return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fwprintf(fp, L"%04u-%02u-%02u %02u:%02u:%02u.%03u %s\n",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             boost::nowide::widen(line).c_str());
    fclose(fp);
}

bool verify_installer_hash(const boost::filesystem::path &file_path,
                           const std::string &expected_sha256,
                           const std::string &expected_md5,
                           std::string &error_message)
{
    error_message.clear();
    const std::string want_sha = normalize_hex_digest(expected_sha256);
    const std::string want_md5 = normalize_hex_digest(expected_md5);

    auto fail = [&](const std::string &short_reason, const std::string &detail) {
        error_message = short_reason;
        const std::string full = "hash verify failed: " + short_reason + "; path=" + file_path.string() +
                                 "; " + detail;
        BOOST_LOG_TRIVIAL(error) << "windows soft update: " << full;
        append_windows_update_log("main: " + full);
        return false;
    };

    if (want_sha.empty() && want_md5.empty())
        return fail("missing file hash in update metadata", "expected_sha256 and expected_md5 are empty");

    if (!want_sha.empty()) {
        std::string actual;
        if (!bbl_calc_sha256(file_path.string(), actual))
            return fail("failed to compute SHA-256", "expected=" + want_sha);
        const std::string got = normalize_hex_digest(actual);
        if (got != want_sha)
            return fail("SHA-256 mismatch", "expected=" + want_sha + "; actual=" + got);
        return true;
    }

    std::string actual_md5;
    if (!bbl_calc_md5(file_path.string(), actual_md5))
        return fail("failed to compute MD5", "expected=" + want_md5);
    const std::string got_md5 = normalize_hex_digest(actual_md5);
    if (got_md5 != want_md5)
        return fail("MD5 mismatch", "expected=" + want_md5 + "; actual=" + got_md5);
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
    auto fail = [&](const std::string &reason) {
        error_message = reason;
        BOOST_LOG_TRIVIAL(error) << "windows soft update: launch failed: " << reason
                                 << "; installer=" << installer_path.string();
        append_windows_update_log("main: launch failed: " + reason + "; installer=" + installer_path.string());
        return false;
    };

    boost::system::error_code ec;
    if (!ensure_windows_updates_dir(ec))
        return fail("cannot create updates directory: " + ec.message());

    const auto src_update = bundled_update_exe_path();
    if (src_update.empty() || !boost::filesystem::exists(src_update))
        return fail("bundled update.exe not found");

    const auto dst_update = windows_updates_dir() / "update.exe";
    boost::filesystem::copy_file(src_update, dst_update, boost::filesystem::copy_option::overwrite_if_exists, ec);
    if (ec)
        return fail("failed to copy update.exe: " + ec.message());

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

    if (!ShellExecuteExW(&sei))
        return fail("ShellExecuteEx failed, GetLastError=" + std::to_string(GetLastError()));
    if (sei.hProcess)
        CloseHandle(sei.hProcess);

    const std::string ok = "launched update.exe for " + installer_path.string() +
                           "; parent_pid=" + std::to_string(GetCurrentProcessId());
    BOOST_LOG_TRIVIAL(info) << "windows soft update: " << ok;
    append_windows_update_log("main: " + ok);
    return true;
}

} // namespace Slic3r

#endif // _WIN32
