// Standalone Windows soft-update helper. No wxWidgets.
// Usage: update.exe "<path-to-installer.exe>" [parent-pid]
// Waits for the launching Orca process (and any leftover orca images) to exit,
// then launches the installer with /UPDATE, maps exit codes to MessageBox
// prompts, and starts snapmaker-orca.exe on success.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <cstdio>
#include <string>

namespace {

constexpr wchar_t kSoftUpdateFlag[] = L"/UPDATE";
constexpr DWORD kErrorCancelled = 1223; // ERROR_CANCELLED
constexpr DWORD kWaitForExitMs = 120000;
constexpr DWORD kPostExitSettleMs = 500;

bool is_image_running(const wchar_t *image_name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    // Fail closed: if we cannot enumerate processes, assume the image may still
    // be running so we wait/timeout instead of starting the installer early.
    if (snap == INVALID_HANDLE_VALUE)
        return true;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, image_name) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

std::wstring updates_dir()
{
    wchar_t *local_app_data = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) || !local_app_data)
        return {};
    std::wstring path(local_app_data);
    CoTaskMemFree(local_app_data);
    path += L"\\snapmaker_Orca\\updates";
    return path;
}

void append_log(const std::wstring &line)
{
    const std::wstring dir = updates_dir();
    if (dir.empty())
        return;
    const size_t slash = dir.rfind(L'\\');
    if (slash != std::wstring::npos)
        CreateDirectoryW(dir.substr(0, slash).c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring log_path = dir + L"\\update.log";
    FILE *fp = nullptr;
    if (_wfopen_s(&fp, log_path.c_str(), L"a") != 0 || !fp)
        return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fwprintf(fp, L"%04u-%02u-%02u %02u:%02u:%02u.%03u %s\n",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             line.c_str());
    fclose(fp);
}

bool companion_cli_running()
{
    // snapmaker_control keeps running ~3s after Orca exits on all platforms.
    // Overwriting resources\snapmaker_control_*.exe while it is alive fails.
    return is_image_running(L"snapmaker_control_windows_x64.exe") ||
           is_image_running(L"snapmaker_control_windows_arm64.exe") ||
           is_image_running(L"snapmaker_connection_windows_x64.exe") ||
           is_image_running(L"snapmaker_connection_windows_arm64.exe");
}

bool wait_for_orca_to_exit(DWORD parent_pid)
{
    HANDLE parent = nullptr;
    if (parent_pid != 0)
        parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);

    bool clean_exit = false;
    const DWORD start = GetTickCount();
    for (;;) {
        const bool parent_alive = parent && WaitForSingleObject(parent, 0) == WAIT_TIMEOUT;
        const bool orca_alive = is_image_running(L"snapmaker-orca.exe") ||
                                is_image_running(L"Snapmaker_Orca.exe");
        const bool companion_alive = companion_cli_running();
        if (!parent_alive && !orca_alive && !companion_alive) {
            clean_exit = true;
            break;
        }
        if (GetTickCount() - start >= kWaitForExitMs) {
            append_log(L"timed out waiting for Snapmaker Orca / control CLI to exit");
            break;
        }
        Sleep(200);
    }
    if (parent)
        CloseHandle(parent);
    if (!clean_exit)
        return false;
    // Let file handles settle after process exit.
    Sleep(kPostExitSettleMs);
    return true;
}

void show_error(const wchar_t *title, const wchar_t *body)
{
    MessageBoxW(nullptr, body, title, MB_OK | MB_ICONERROR);
}

std::wstring read_install_location()
{
    HKEY key = nullptr;
    const wchar_t *paths[] = {
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Snapmaker_Orca",
        L"Software\\Snapmaker\\Snapmaker_Orca",
    };
    for (const wchar_t *subkey : paths) {
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS)
            continue;
        wchar_t buffer[MAX_PATH] = {0};
        DWORD type = 0;
        DWORD size = sizeof(buffer);
        const wchar_t *value_names[] = {L"InstallLocation", L"InstallPath", L""};
        for (const wchar_t *name : value_names) {
            size = sizeof(buffer);
            if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(buffer), &size) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ) && buffer[0] != L'\0') {
                RegCloseKey(key);
                std::wstring path(buffer);
                while (!path.empty() && (path.back() == L'\\' || path.back() == L'/'))
                    path.pop_back();
                return path;
            }
        }
        RegCloseKey(key);
    }
    return {};
}

bool file_exists(const std::wstring &path)
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

int launch_orca(const std::wstring &install_dir)
{
    std::wstring exe = install_dir + L"\\snapmaker-orca.exe";
    if (!file_exists(exe))
        exe = install_dir + L"\\Snapmaker_Orca.exe";
    if (!file_exists(exe)) {
        show_error(L"Snapmaker Orca", L"Installation finished, but snapmaker-orca.exe was not found.");
        return 1;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"open";
    sei.lpFile = exe.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        show_error(L"Snapmaker Orca", L"Failed to start Snapmaker Orca after update.");
        return 1;
    }
    if (sei.hProcess)
        CloseHandle(sei.hProcess);
    return 0;
}

int run_installer(const std::wstring &installer)
{
    append_log(L"starting installer: " + installer);
    if (!file_exists(installer)) {
        append_log(L"installer package not found: " + installer);
        show_error(L"Snapmaker Orca Update", L"Installer package was not found.");
        return 1;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = installer.c_str();
    sei.lpParameters = kSoftUpdateFlag;
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        const DWORD err = GetLastError();
        append_log(L"ShellExecuteEx(runas) failed: GetLastError=" + std::to_wstring(err) +
                   L"; installer=" + installer);
        if (err == kErrorCancelled) {
            // System UAC cancel already showed UI; optional brief note.
            MessageBoxW(nullptr,
                        L"Update was cancelled because elevation was denied.",
                        L"Snapmaker Orca Update",
                        MB_OK | MB_ICONINFORMATION);
            return static_cast<int>(err);
        }
        wchar_t buf[256];
        swprintf_s(buf, L"Failed to start the installer (error %lu).\nYou can run the package manually from:\n%%LOCALAPPDATA%%\\snapmaker_Orca\\updates",
                   err);
        show_error(L"Snapmaker Orca Update", buf);
        return static_cast<int>(err);
    }

    if (!sei.hProcess) {
        append_log(L"installer started without process handle: " + installer);
        show_error(L"Snapmaker Orca Update", L"Installer did not start.");
        return 1;
    }

    WaitForSingleObject(sei.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(sei.hProcess, &exit_code);
    CloseHandle(sei.hProcess);

    append_log(L"installer exit code: " + std::to_wstring(exit_code) + L"; installer=" + installer);

    if (exit_code == 0) {
        const std::wstring install_dir = read_install_location();
        if (install_dir.empty()) {
            append_log(L"install finished but InstallLocation registry is empty");
            show_error(L"Snapmaker Orca Update",
                       L"Update finished, but the install location could not be read from the registry.\n"
                       L"Please start Snapmaker Orca from the Start Menu.");
            return 0;
        }
        append_log(L"launching orca from: " + install_dir);
        return launch_orca(install_dir);
    }

    if (exit_code == 7) {
        append_log(L"installer failed: files in use (exit 7)");
        show_error(L"Snapmaker Orca Update",
                   L"Update failed: Snapmaker Orca is still running and files are in use.\n"
                   L"Close the application, then run the installer again from:\n"
                   L"%LOCALAPPDATA%\\snapmaker_Orca\\updates");
        return 7;
    }
    if (exit_code == 8) {
        append_log(L"installer failed: previous uninstall failed (exit 8)");
        show_error(L"Snapmaker Orca Update",
                   L"Update failed: the previous version could not be uninstalled.\n"
                   L"You can run the installer manually from:\n"
                   L"%LOCALAPPDATA%\\snapmaker_Orca\\updates");
        return 8;
    }
    if (exit_code == 9) {
        append_log(L"installer failed: missing snapmaker-orca.exe in package (exit 9)");
        show_error(L"Snapmaker Orca Update",
                   L"Update failed: the installer package is missing the main executable.\n"
                   L"Please download the package again.");
        return 9;
    }

    append_log(L"installer failed: unexpected exit code " + std::to_wstring(exit_code));
    wchar_t buf[320];
    swprintf_s(buf,
               L"Update failed with exit code %lu.\n"
               L"You can run the installer manually from:\n"
               L"%%LOCALAPPDATA%%\\snapmaker_Orca\\updates",
               exit_code);
    show_error(L"Snapmaker Orca Update", buf);
    return static_cast<int>(exit_code);
}

std::wstring trim_quotes(std::wstring value)
{
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
        return value.substr(1, value.size() - 2);
    return value;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 2) {
        show_error(L"Snapmaker Orca Update", L"Usage: update.exe \"<installer-path>\" [parent-pid]");
        if (argv)
            LocalFree(argv);
        return 1;
    }

    const std::wstring installer = trim_quotes(argv[1]);
    DWORD parent_pid = 0;
    if (argc >= 3)
        parent_pid = wcstoul(argv[2], nullptr, 10);
    LocalFree(argv);

    append_log(L"update.exe started; installer=" + installer + L"; parent_pid=" + std::to_wstring(parent_pid));
    // Main app launches us then closes; do not start NSIS while files are locked.
    if (!wait_for_orca_to_exit(parent_pid)) {
        append_log(L"abort before install: Orca or companion CLI still running after wait");
        show_error(L"Snapmaker Orca Update",
                   L"Update failed: Snapmaker Orca (or companion CLI) is still running.\n"
                   L"Close the application, then run the installer again from:\n"
                   L"%LOCALAPPDATA%\\snapmaker_Orca\\updates");
        return 7;
    }
    append_log(L"processes cleared; launching installer");
    return run_installer(installer);
}
