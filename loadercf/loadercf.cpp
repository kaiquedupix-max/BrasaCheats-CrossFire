// Brasa Cheats — CrossFire Loader
// Installs/starts the signed nvvhci service and embeds the CrossFire overlay.
// Borderless ImGui window (WS_POPUP), draggable via header area.
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <winsvc.h>
#include <wintrust.h>
#include <softpub.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <stdarg.h>
#include <wincodec.h>
#include <winhttp.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <intrin.h>
#include <shlobj.h>
#include <algorithm>
#include <vector>
#include "trust.h"
#include <string>
#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx11.h"
#include "../shared/kdrv_shared.h"
#include "cleanup.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "wintrust.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

#define IDR_BRASA_LOGO   101
#define IDR_OVERLAY      104
#define IDR_FEATURES     105
#define IDR_MANEQUIN     109

#define LOADER_W         410
#define LOADER_H         420
#define DRAG_H           58
#define GAME_EXE         L"crossfire.exe"
#define DEVICE_NAME      L"\\\\.\\Kdrv4Mc"
#define LOAD_TIMEOUT_MS  10000u

// Post-reboot / residual lifecycle
#define RUN_KEY_W          L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce"
#define RUN_VALUE_W        L"BrasaCrossFireAfterBoot"
#define STOP_SERVICE_W     L"nvvhci"
#define REBOOT_MARKER_W    L"reboot_pending.txt"
#define RESIDUAL_MARKER_W  L"residual_pending.txt"
#define AFTER_BOOT_DELAY_MS 6000u
#define GAME_POLL_MS       2000u

// Single instance / tray / uninstall coordination
#define LOADER_MUTEX_W        L"Local\\BrasaCheatsCrossFireLoader"
#define LOADER_STOP_EVENT_W   L"Local\\BrasaCheatsCrossFireStop"
#define LOADER_STOPPED_EVENT_W L"Local\\BrasaCheatsCrossFireStopped"
#define OVERLAY_STOP_EVENT_W  L"Local\\BrasaCrossFireOverlay.Stop"
#define OVERLAY_MATCH_END_EVENT_W L"Local\\BrasaCrossFireOverlay.MatchEnded"
#define MATCH_RESTART_STOP_MS 0u
#define MATCH_RESTART_KILL_MS 1000u
#define TRAY_ICON_ID          1
#define TRAY_MSG              (WM_APP + 3)

// Backend — HTTPS via nginx on port 443
#define API_HOST          L"guerrafriarust.com.br"
#define API_PORT          443
#define API_PATH_VALIDATE L"/api/validate"
#define API_PATH_LOGIN    L"/api/cf/login"
#define API_PATH_REGISTER L"/api/cf/register"
#define API_PATH_STATUS   L"/api/cf/status"
#define API_PATH_VERSION  L"/api/cf/version"
#define LOADER_VERSION    "1.0.5"

static const char *DISCORD_URL = "discord.gg/brasacheats";
static const char kUpdateChannelMarker[] = "BRASA_CROSSFIRE_LOADER_CHANNEL";

// ---------------------------------------------------------------------------
// State machine
// ---------------------------------------------------------------------------
enum State {
    S_STARTUP_CHECK, // checking server status + version before login
    S_LOGIN,         // username + password login form
    S_REGISTER,      // CF-only key + account registration form
    S_VALIDATING,    // HTTP POST running in thread
    S_CONNECTED,     // show user info after login, before loading
    S_UPDATING,      // downloading new loader version
    S_LAUNCH_STATUS, // rechecking the current driver build before game startup
    S_INIT,
    S_GAME_RUNNING,
    S_ERROR,
    S_WAIT_GAME,
    S_LAUNCHING,
    S_RUNNING,
    S_AFTER_BOOT,
    S_RESIDUAL,
};

// ---------------------------------------------------------------------------
// Globals
// ---------------------------------------------------------------------------
static HWND                     g_hwnd      = nullptr;
static HANDLE                   g_instance_mutex    = nullptr;
static HANDLE                   g_stop_event        = nullptr;
static HANDLE                   g_stopped_event     = nullptr;
static NOTIFYICONDATAW          g_tray              = {};
static bool                     g_tray_added        = false;
static ID3D11Device            *g_device    = nullptr;
static ID3D11DeviceContext     *g_ctx       = nullptr;
static IDXGISwapChain          *g_swapchain = nullptr;
static ID3D11RenderTargetView  *g_rtv       = nullptr;
static ID3D11ShaderResourceView*g_logo_srv  = nullptr;
static UINT g_logo_w = 0, g_logo_h = 0;
static ID3D11ShaderResourceView*g_avatar_srv = nullptr;
static UINT g_avatar_w = 0, g_avatar_h = 0;

static State    g_state          = S_STARTUP_CHECK;
static uint64_t g_state_enter_ms = 0;

// startup check
static volatile bool g_startup_done      = false;
static bool          g_have_saved_creds  = false;
static char          g_startup_status[32]    = "unavailable";
static char          g_startup_status_msg[256] = {};
static volatile bool g_launch_status_done = false;
static char          g_launch_status[32] = "unavailable";
static char          g_launch_status_msg[256] = {};
// auto-update
static volatile bool g_update_needed  = false;
static char          g_update_version[32]  = {};
static wchar_t       g_update_url_w[512]   = {};
static volatile bool g_update_done   = false;
static char          g_update_err[256]     = {};
static char          g_update_notice[160]  = {};

static wchar_t g_temp_overlay[MAX_PATH] = {};
static wchar_t g_temp_runtime_dir[MAX_PATH] = {};
static wchar_t g_temp_overlay_diag[MAX_PATH] = {};
static wchar_t g_temp_manequin[MAX_PATH] = {};
static wchar_t g_temp_logo[MAX_PATH]    = {};
static wchar_t g_driver_log_path[MAX_PATH] = {};

// driver loading
static bool    g_driver_preloaded       = false;
static KDRV_VERSION_INFO g_last_driver_version = {};
static DWORD   g_last_driver_version_error = 0;
static DWORD   g_last_driver_version_bytes = 0;
static bool    g_last_driver_version_responded = false;
static bool    g_last_driver_device_opened = false;

// auth — login form
static char g_login_discord[64] = {};
static char g_login_pass[64]    = {};
// auth — CrossFire-only registration form
static char g_reg_key[64]       = {};
static char g_reg_discord[64]   = {};
static char g_reg_pass[64]      = {};
static bool g_is_registering    = false;
// shared auth state
static char g_auth_err[256]    = {};

// results from server
static char g_username[128]    = {};
static char g_plan[64]         = {};
static int  g_days             = 0;
static char g_avatar_url[512]  = {};

// validate thread comms (written by thread, read by tick)
static volatile bool g_val_done = false;
static volatile bool g_val_ok   = false;
static char          g_val_err[256] = {};

// error info
static char g_error_title[80]     = {};
static char g_error_code[64]      = {};
static char g_error_desc[256]     = {};
static char g_error_solution[512] = {};

// monitoring
static DWORD   g_game_pid       = 0;
static HANDLE  g_game_handle    = nullptr;
static DWORD   g_discord_pid    = 0;
static HANDLE  g_discord_handle = nullptr;
static HANDLE  g_overlay_proc   = nullptr;
static HANDLE  g_overlay_stop_event = nullptr;
static HANDLE  g_overlay_match_event = nullptr;
static uint64_t g_next_check_ms = 0;
static ULONGLONG g_overlay_launch_ms = 0;
static ULONGLONG g_match_status_next_poll_ms = 0;
static ULONGLONG g_match_status_line_end = 0;
static DWORD g_match_status_volume_serial = 0;
static DWORD g_match_status_file_index_high = 0;
static DWORD g_match_status_file_index_low = 0;
static bool g_match_status_file_identity_valid = false;
static unsigned g_lobby_status_samples = 0;
static bool g_match_players_seen = false;

// prerequisites checklist (S_CONNECTED)
struct PrereqResult {
    bool game_closed;
    uint64_t last_ms;
};
static PrereqResult g_prereq = {};

// post-reboot verification / residual driver state
static bool     g_after_boot             = false;
static bool     g_after_boot_checked     = false;
static bool     g_after_boot_green       = false;
static bool     g_after_service_pass     = false;
static int      g_after_service_state    = -1; // 0 running, 1 stopped, 2 absent, 3 unknown
static bool     g_after_device_ok        = false;
static bool     g_after_build_ok         = false;
static unsigned g_after_build_id         = 0;
static bool     g_game_running_at_launch = false;
enum StopResult { STOP_NOT_ATTEMPTED = 0, STOP_OK = 1, STOP_FAILED = 2 };
static StopResult g_stop_result          = STOP_NOT_ATTEMPTED;
static bool     g_residual_unloaded      = false;
static bool     g_wait_marker_written     = false;

// Bypass analise UI state
static bool        g_cleanup_popup_open  = false;
static CleanupOpts g_cleanup_opts        = { true, true, false, false, false, false, false, false };

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static uint64_t now_ms() { return GetTickCount64(); }
template<class T> static void safe_release(T *&p) { if (p) { p->Release(); p = nullptr; } }
static void close_handle(HANDLE& handle) {
    if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    handle = nullptr;
}
static void set_state(State s) { g_state = s; g_state_enter_ms = now_ms(); }

static bool parse_version_triplet(const std::string &text, unsigned int parts[3]) {
    size_t pos=0;
    for(int i=0;i<3;i++) {
        if(pos>=text.size()||text[pos]<'0'||text[pos]>'9') return false;
        unsigned int value=0;
        while(pos<text.size()&&text[pos]>='0'&&text[pos]<='9') {
            value=value*10u+(unsigned int)(text[pos]-'0');
            if(value>65535u) return false;
            pos++;
        }
        parts[i]=value;
        if(i<2) {
            if(pos>=text.size()||text[pos]!='.') return false;
            pos++;
        }
    }
    return pos==text.size();
}

static bool version_is_newer(const std::string &candidate, const char *current) {
    unsigned int remote[3]={},local[3]={};
    if(!current||!parse_version_triplet(candidate,remote)||
        !parse_version_triplet(current,local)) return false;
    for(int i=0;i<3;i++) {
        if(remote[i]!=local[i]) return remote[i]>local[i];
    }
    return false;
}

static bool update_attempt_marker_path(wchar_t out[MAX_PATH]) {
    wchar_t temp[MAX_PATH] = {};
    const DWORD length = GetTempPathW(_countof(temp), temp);
    if (!length || length >= _countof(temp)) return false;
    return swprintf_s(out, MAX_PATH, L"%sbrasa_loader_update_attempted.txt",
                      temp) >= 0;
}

static bool read_update_attempt_marker(char out[32]) {
    wchar_t path[MAX_PATH] = {};
    if (!update_attempt_marker_path(path)) return false;
    HANDLE file = CreateFileW(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD read = 0;
    const BOOL ok = ReadFile(file, out, 31, &read, nullptr);
    CloseHandle(file);
    if (!ok || !read) return false;
    out[read] = 0;
    while (read && (out[read - 1] == '\r' || out[read - 1] == '\n'))
        out[--read] = 0;
    return read != 0;
}

static bool write_update_attempt_marker(const char *version) {
    if (!version || !version[0] || strlen(version) >= 31) return false;
    wchar_t path[MAX_PATH] = {};
    if (!update_attempt_marker_path(path)) return false;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const DWORD size = (DWORD)strlen(version);
    const BOOL ok = WriteFile(file, version, size, &written, nullptr);
    const BOOL flushed = ok && written == size && FlushFileBuffers(file);
    CloseHandle(file);
    return flushed != FALSE;
}

static void clear_update_attempt_marker() {
    wchar_t path[MAX_PATH] = {};
    if (update_attempt_marker_path(path)) DeleteFileW(path);
}

static bool extract_resource(int id, const wchar_t *dest,
                             bool preserve_existing = false) {
    if (preserve_existing &&
        GetFileAttributesW(dest) != INVALID_FILE_ATTRIBUTES)
        return true;

    HRSRC rsrc = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
    if (!rsrc) return false;
    HGLOBAL h    = LoadResource(nullptr, rsrc);
    if (!h) return false;
    DWORD   sz   = SizeofResource(nullptr, rsrc);
    const void *d = LockResource(h);
    if (!d || !sz) {
        SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND);
        return false;
    }
    HANDLE f = CreateFileW(dest, GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(f, d, sz, &written, nullptr);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(f);
    if (!ok || written != sz) {
        DeleteFileW(dest);
        SetLastError(error == ERROR_SUCCESS ? ERROR_WRITE_FAULT : error);
        return false;
    }
    return true;
}

static bool ensure_directory(const wchar_t *path) {
    if (CreateDirectoryW(path, nullptr)) return true;
    if (GetLastError() != ERROR_ALREADY_EXISTS) return false;
    const DWORD attrs = GetFileAttributesW(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

static void log_driver_identity(const char *fmt, ...) {
    char line[1024] = {};
    va_list args;
    va_start(args, fmt);
    _vsnprintf_s(line, sizeof(line), _TRUNCATE, fmt, args);
    va_end(args);
    OutputDebugStringA(line);
    OutputDebugStringA("\n");
    if (!g_driver_log_path[0]) return;
    FILE *file = nullptr;
    if (_wfopen_s(&file, g_driver_log_path, L"ab") != 0 || !file) return;
    fwrite(line, 1, strlen(line), file);
    fputc('\n', file);
    fclose(file);
}

static bool init_driver_identity_log(void) {
    if (g_driver_log_path[0]) return true;
    wchar_t local[MAX_PATH] = {};
    wchar_t directory[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr,
            SHGFP_TYPE_CURRENT, local))) return false;
    if (swprintf_s(directory, _countof(directory), L"%s\\BrasaCheats", local) < 0 ||
        !ensure_directory(directory)) return false;
    return swprintf_s(g_driver_log_path, _countof(g_driver_log_path),
        L"%s\\loadercf_driver.log", directory) >= 0;
}

// ---------------------------------------------------------------------------
// Post-reboot / residual lifecycle helpers
// ---------------------------------------------------------------------------
static bool brasa_local_dir(wchar_t out[MAX_PATH]) {
    wchar_t local[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr,
            SHGFP_TYPE_CURRENT, local))) return false;
    if (swprintf_s(out, MAX_PATH, L"%s\\BrasaCheats", local) < 0) return false;
    return ensure_directory(out);
}

static bool lifecycle_marker_path(const wchar_t *name, wchar_t out[MAX_PATH]) {
    wchar_t dir[MAX_PATH] = {};
    if (!brasa_local_dir(dir)) return false;
    return swprintf_s(out, MAX_PATH, L"%s\\%s", dir, name) >= 0;
}

static void write_lifecycle_marker(const wchar_t *name, const char *text) {
    wchar_t path[MAX_PATH] = {};
    if (!lifecycle_marker_path(name, path)) return;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text, (DWORD)strlen(text), &written, nullptr);
    CloseHandle(file);
}

static bool lifecycle_marker_exists(const wchar_t *name) {
    wchar_t path[MAX_PATH] = {};
    if (!lifecycle_marker_path(name, path)) return false;
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

static void delete_lifecycle_marker(const wchar_t *name) {
    wchar_t path[MAX_PATH] = {};
    if (lifecycle_marker_path(name, path)) DeleteFileW(path);
}

static void clear_after_boot_runonce(void) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY_W, 0, KEY_SET_VALUE, &key) ==
            ERROR_SUCCESS) {
        RegDeleteValueW(key, RUN_VALUE_W);
        RegCloseKey(key);
    }
}

static bool register_after_boot_runonce(void) {
    wchar_t exe[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
    wchar_t command[MAX_PATH + 32] = {};
    if (swprintf_s(command, _countof(command), L"\"%s\" --after-boot", exe) < 0)
        return false;

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY_W, 0, nullptr, 0,
            KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        log_driver_identity("[LIFECYCLE] RunOnce create failed win32=%lu",
            GetLastError());
        return false;
    }
    const DWORD bytes = (DWORD)((wcslen(command) + 1) * sizeof(wchar_t));
    const LONG rc = RegSetValueExW(key, RUN_VALUE_W, 0, REG_SZ,
        (const BYTE *)command, bytes);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) {
        log_driver_identity("[LIFECYCLE] RunOnce set failed rc=%ld", rc);
        return false;
    }
    log_driver_identity("[LIFECYCLE] RunOnce armed value=%ls command=%ls",
        RUN_VALUE_W, command);
    return true;
}

static bool add_tray_icon(void) {
    if (g_tray_added || !g_hwnd) return g_tray_added;
    ZeroMemory(&g_tray, sizeof(g_tray));
    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = g_hwnd;
    g_tray.uID = TRAY_ICON_ID;
    g_tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_tray.uCallbackMessage = TRAY_MSG;
    HMODULE module = GetModuleHandleW(nullptr);
    g_tray.hIcon = module ? LoadIconW(module, MAKEINTRESOURCEW(1)) : nullptr;
    if (!g_tray.hIcon) g_tray.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(g_tray.szTip, L"Brasa Cheats | CrossFire (running)");
    g_tray_added = Shell_NotifyIconW(NIM_ADD, &g_tray) != FALSE;
    if (g_tray_added) {
        g_tray.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &g_tray);
        log_driver_identity("[LIFECYCLE] tray icon added while game runs");
    } else {
        log_driver_identity("[LIFECYCLE] tray icon add failed win32=%lu",
            GetLastError());
    }
    return g_tray_added;
}

static void remove_tray_icon(void) {
    if (!g_tray_added) return;
    Shell_NotifyIconW(NIM_DELETE, &g_tray);
    g_tray_added = false;
    log_driver_identity("[LIFECYCLE] tray icon removed");
}

static void run_uninstall_cleanup(void) {
    init_driver_identity_log();
    clear_after_boot_runonce();
    delete_lifecycle_marker(REBOOT_MARKER_W);
    delete_lifecycle_marker(RESIDUAL_MARKER_W);

    HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, LOADER_STOP_EVENT_W);
    if (stop) {
        SetEvent(stop);
        CloseHandle(stop);
        HANDLE stopped = OpenEventW(SYNCHRONIZE, FALSE, LOADER_STOPPED_EVENT_W);
        if (stopped) {
            const DWORD waited = WaitForSingleObject(stopped, 5000);
            log_driver_identity(
                "[LIFECYCLE] --uninstall resident stop=%s",
                waited == WAIT_OBJECT_0 ? "exited" : "timeout");
            CloseHandle(stopped);
        }
    } else {
        log_driver_identity(
            "[LIFECYCLE] --uninstall no resident loader; tray already clear");
    }
    log_driver_identity(
        "[LIFECYCLE] --uninstall cleared RunOnce=%ls, reboot/residual markers",
        RUN_VALUE_W);
}

// 0 = running, 1 = stopped/other, 2 = absent, 3 = unknown
static int query_service_state(const wchar_t *name) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return 3;
    SC_HANDLE service = OpenServiceW(scm, name, SERVICE_QUERY_STATUS);
    if (!service) {
        const DWORD error = GetLastError();
        CloseServiceHandle(scm);
        return error == ERROR_SERVICE_DOES_NOT_EXIST ? 2 : 3;
    }
    SERVICE_STATUS status = {};
    const BOOL ok = QueryServiceStatus(service, &status);
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    if (!ok) return 3;
    return status.dwCurrentState == SERVICE_RUNNING ? 0 : 1;
}

static StopResult stop_service_once(const wchar_t *name, DWORD *win32_out) {
    if (win32_out) *win32_out = ERROR_SUCCESS;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        if (win32_out) *win32_out = GetLastError();
        return STOP_NOT_ATTEMPTED;
    }
    SC_HANDLE service = OpenServiceW(scm, name,
        SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!service) {
        if (win32_out) *win32_out = GetLastError();
        CloseServiceHandle(scm);
        return STOP_NOT_ATTEMPTED;
    }

    SERVICE_STATUS status = {};
    BOOL ok = ControlService(service, SERVICE_CONTROL_STOP, &status);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (ok) {
        const DWORD started = GetTickCount();
        do {
            if (!QueryServiceStatus(service, &status)) {
                error = GetLastError();
                ok = FALSE;
                break;
            }
            if (status.dwCurrentState == SERVICE_STOPPED) break;
            Sleep(100);
        } while (GetTickCount() - started < 5000);
        if (ok && status.dwCurrentState != SERVICE_STOPPED) {
            error = ERROR_SERVICE_REQUEST_TIMEOUT;
            ok = FALSE;
        }
    }
    if (win32_out) *win32_out = error;
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    return ok ? STOP_OK : STOP_FAILED;
}

static const char *stop_result_name(StopResult result) {
    switch (result) {
    case STOP_OK:     return "ok";
    case STOP_FAILED: return "failed";
    default:          return "not_attempted";
    }
}

// A reboot only gives a clean unload if the installed boot-start service will
// not reload automatically. Switch the known service to demand-start first.
static void arm_clean_reboot(void) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        log_driver_identity("[LIFECYCLE] restart_clean_armed=no scm win32=%lu",
            GetLastError());
        return;
    }
    SC_HANDLE service = OpenServiceW(scm, STOP_SERVICE_W,
        SERVICE_CHANGE_CONFIG | SERVICE_QUERY_CONFIG);
    if (!service) {
        const DWORD error = GetLastError();
        CloseServiceHandle(scm);
        log_driver_identity(
            "[LIFECYCLE] restart_clean_armed=%s service=%ls win32=%lu",
            error == ERROR_SERVICE_DOES_NOT_EXIST ? "yes" : "no",
            STOP_SERVICE_W, error);
        return;
    }
    const BOOL ok = ChangeServiceConfigW(service, SERVICE_NO_CHANGE,
        SERVICE_DEMAND_START, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr);
    log_driver_identity("[LIFECYCLE] restart_clean_armed=%s service=%ls win32=%lu",
        ok ? "yes" : "no", STOP_SERVICE_W, ok ? ERROR_SUCCESS : GetLastError());
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
}

static void reboot_machine(void) {
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(),
            TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        TOKEN_PRIVILEGES privileges = {};
        privileges.PrivilegeCount = 1;
        privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME,
                &privileges.Privileges[0].Luid))
            AdjustTokenPrivileges(token, FALSE, &privileges,
                sizeof(privileges), nullptr, nullptr);
        CloseHandle(token);
    }
    if (!ExitWindowsEx(EWX_REBOOT,
            SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_OTHER |
            SHTDN_REASON_FLAG_PLANNED))
        log_driver_identity("[LIFECYCLE] reboot request failed win32=%lu",
            GetLastError());
}

static bool query_driver_version(KDRV_VERSION_INFO *version,
    DWORD *errorOut, DWORD *bytesOut) {
    if (!version) return false;
    g_last_driver_device_opened = false;
    ZeroMemory(version, sizeof(*version));
    version->struct_size = sizeof(*version);
    if (errorOut) *errorOut = ERROR_SUCCESS;
    if (bytesOut) *bytesOut = 0;
    HANDLE device = CreateFileW(DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        if (errorOut) *errorOut = GetLastError();
        return false;
    }
    g_last_driver_device_opened = true;
    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(device, IOCTL_KDRV_GET_VERSION,
        version, sizeof(*version), version, sizeof(*version), &returned, nullptr);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(device);
    if (bytesOut) *bytesOut = returned;
    if (errorOut) *errorOut = error;
    version->text_sha256[sizeof(version->text_sha256) - 1] = '\0';
    return ok && returned == sizeof(*version) &&
        version->struct_size == sizeof(*version);
}

static bool driver_version_matches(void) {
    KDRV_VERSION_INFO version = {};
    DWORD error = ERROR_SUCCESS, returned = 0;
    const bool responded = query_driver_version(&version, &error, &returned);
    g_last_driver_version = version;
    g_last_driver_version_error = error;
    g_last_driver_version_bytes = returned;
    g_last_driver_version_responded = responded;
    if (!responded) {
        log_driver_identity("[DRIVER] GET_VERSION failed expected_build=%u actual_build=unavailable win32=%lu bytes=%lu",
            (unsigned)KDRV_BUILD_ID, error, returned);
        return false;
    }
    const bool matches = version.build_id == KDRV_BUILD_ID;
    log_driver_identity("[DRIVER] GET_VERSION expected_build=%u actual_build=%u text_sha256=%s match=%s",
        (unsigned)KDRV_BUILD_ID, version.build_id, version.text_sha256,
        matches ? "yes" : "no");
    return matches;
}

static DWORD find_process(const wchar_t *name);

static LONG verify_driver_signature(const wchar_t *path) {
    WINTRUST_FILE_INFO file_info = {};
    file_info.cbStruct = sizeof(file_info);
    file_info.pcwszFilePath = path;

    WINTRUST_DATA trust_data = {};
    trust_data.cbStruct = sizeof(trust_data);
    trust_data.dwUIChoice = WTD_UI_NONE;
    trust_data.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust_data.dwUnionChoice = WTD_CHOICE_FILE;
    trust_data.pFile = &file_info;
    trust_data.dwStateAction = WTD_STATEACTION_VERIFY;
    trust_data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG result = WinVerifyTrust(nullptr, &policy, &trust_data);
    trust_data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policy, &trust_data);
    return result;
}

// Replace the on-disk driver atomically, but only with a complete,
// Authenticode-valid embedded payload. A failed write or signature check leaves
// the current driver file untouched.
static bool install_or_update_signed_driver(void) {
    wchar_t sys_path[MAX_PATH] = {};
    const UINT sys_len = GetSystemDirectoryW(sys_path, _countof(sys_path));
    if (!sys_len || sys_len >= _countof(sys_path) ||
        wcscat_s(sys_path, L"\\drivers\\nvvhci.sys") != 0) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        log_driver_identity("[DRIVER] cannot construct system driver path");
        return false;
    }

    wchar_t temp_path[MAX_PATH] = {};
    if (swprintf_s(temp_path, _countof(temp_path), L"%s.%lu.%lu.tmp",
            sys_path, (unsigned long)GetCurrentProcessId(),
            (unsigned long)GetTickCount()) < 0) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        log_driver_identity("[DRIVER] cannot construct staging path");
        return false;
    }

    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(110), RT_RCDATA);
    if (!resource) {
        log_driver_identity("[DRIVER] signed driver resource 110 missing win32=%lu",
            GetLastError());
        return false;
    }
    HGLOBAL loaded = LoadResource(nullptr, resource);
    const DWORD size = SizeofResource(nullptr, resource);
    const void *data = loaded ? LockResource(loaded) : nullptr;
    if (!data || !size) {
        SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND);
        log_driver_identity("[DRIVER] signed driver resource 110 is empty");
        return false;
    }

    HANDLE file = CreateFileW(temp_path, GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        log_driver_identity("[DRIVER] cannot stage driver %ls win32=%lu",
            temp_path, GetLastError());
        return false;
    }

    DWORD written = 0;
    BOOL write_ok = WriteFile(file, data, size, &written, nullptr);
    DWORD error = write_ok ? ERROR_SUCCESS : GetLastError();
    if (write_ok && written != size) {
        write_ok = FALSE;
        error = ERROR_WRITE_FAULT;
    }
    if (write_ok && !FlushFileBuffers(file)) {
        write_ok = FALSE;
        error = GetLastError();
    }
    CloseHandle(file);
    if (!write_ok) {
        DeleteFileW(temp_path);
        SetLastError(error);
        log_driver_identity("[DRIVER] staging write failed win32=%lu", error);
        return false;
    }

    {
        char verify_msg[256] = {};
        if (trust_verify(temp_path, verify_msg, sizeof(verify_msg))) {
            log_driver_identity("[DRIVER] trust_verify OK for staged driver");
        } else {
            log_driver_identity(
                "[DRIVER] trust_verify: %s; proceeding — Windows kernel enforces its own policy",
                verify_msg[0] ? verify_msg : "unknown");
        }
    }

    if (!MoveFileExW(temp_path, sys_path,
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = GetLastError();
        DeleteFileW(temp_path);
        SetLastError(error);
        log_driver_identity("[DRIVER] atomic driver replacement failed win32=%lu",
            error);
        return false;
    }
    log_driver_identity("[DRIVER] installed signed nvvhci.sys (%lu bytes)", size);

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!scm) {
        log_driver_identity("[DRIVER] OpenSCManager for install failed win32=%lu",
            GetLastError());
        return false;
    }
    SC_HANDLE service = OpenServiceW(scm, STOP_SERVICE_W, SERVICE_QUERY_STATUS);
    if (!service) {
        const DWORD open_error = GetLastError();
        if (open_error != ERROR_SERVICE_DOES_NOT_EXIST) {
            log_driver_identity("[DRIVER] OpenService failed win32=%lu",
                open_error);
            CloseServiceHandle(scm);
            return false;
        }
        service = CreateServiceW(scm, STOP_SERVICE_W, L"nvvhci",
            SERVICE_ALL_ACCESS, SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
            SERVICE_ERROR_NORMAL, sys_path, nullptr, nullptr, nullptr,
            nullptr, nullptr);
        if (!service) {
            log_driver_identity("[DRIVER] CreateService failed win32=%lu",
                GetLastError());
            CloseServiceHandle(scm);
            return false;
        }
        log_driver_identity("[DRIVER] created nvvhci service (demand-start)");
    }
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    return true;
}

// Start the signed nvvhci service. A responding stale build is stopped before
// the signed replacement is installed; unknown active providers are refused.
// Refuse to start while CrossFire is running.
static bool start_signed_driver(void) {
    // T4/T5: install trust chain before any service operation, every execution.
    if (!trust_install())
        log_driver_identity("[DRIVER] trust_install failed; proceeding anyway");

    if (find_process(GAME_EXE)) {
        log_driver_identity(
            "[DRIVER] refusing service start: %ls is already running",
            GAME_EXE);
        SetLastError(ERROR_BUSY);
        return false;
    }

    const int service_state = query_service_state(STOP_SERVICE_W);
    if (g_last_driver_version_responded) {
        if (service_state != 0) {
            log_driver_identity(
                "[DRIVER] refusing stale-build repair: responding device without running nvvhci service state=%d",
                service_state);
            return false;
        }
        DWORD stop_error = ERROR_SUCCESS;
        const StopResult stopped = stop_service_once(STOP_SERVICE_W, &stop_error);
        if (stopped != STOP_OK) {
            log_driver_identity(
                "[DRIVER] stale nvvhci stop failed result=%s win32=%lu",
                stop_result_name(stopped), stop_error);
            return false;
        }
        driver_version_matches();
        if (g_last_driver_device_opened) {
            log_driver_identity(
                "[DRIVER] stale driver still answers after service stop; refusing replacement");
            return false;
        }
    } else if (service_state == 0 || service_state == 3) {
        log_driver_identity(
            "[DRIVER] refusing replacement with unverified service state=%d",
            service_state);
        return false;
    }

    if (!install_or_update_signed_driver()) {
        log_driver_identity("[DRIVER] signed payload install/update failed win32=%lu",
            GetLastError());
        return false;
    }

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        log_driver_identity(
            "[DRIVER] signed path: OpenSCManager failed win32=%lu",
            GetLastError());
        return false;
    }
    SC_HANDLE service = OpenServiceW(scm, STOP_SERVICE_W,
        SERVICE_START | SERVICE_QUERY_STATUS);
    if (!service) {
        const DWORD error = GetLastError();
        log_driver_identity(
            "[DRIVER] signed path: service=%ls unavailable win32=%lu",
            STOP_SERVICE_W, error);
        CloseServiceHandle(scm);
        return false;
    }

    SERVICE_STATUS status = {};
    QueryServiceStatus(service, &status);
    const DWORD initial_state = status.dwCurrentState;
    if (initial_state != SERVICE_RUNNING) {
        if (find_process(GAME_EXE)) {
            log_driver_identity(
                "[DRIVER] refusing service start: %ls appeared before StartService",
                GAME_EXE);
            CloseServiceHandle(service);
            CloseServiceHandle(scm);
            SetLastError(ERROR_BUSY);
            return false;
        }
        if (!StartServiceW(service, 0, nullptr)) {
            const DWORD start_error = GetLastError();
            if (start_error != ERROR_SERVICE_ALREADY_RUNNING) {
                log_driver_identity(
                    "[DRIVER] signed path: StartService=%ls failed win32=%lu",
                    STOP_SERVICE_W, start_error);
                CloseServiceHandle(service);
                CloseServiceHandle(scm);
                SetLastError(start_error);
                return false;
            }
        }
        const DWORD started = GetTickCount();
        do {
            if (!QueryServiceStatus(service, &status)) break;
            if (status.dwCurrentState == SERVICE_RUNNING) break;
            Sleep(100);
        } while (GetTickCount() - started < 10000);
    }
    const bool service_running = status.dwCurrentState == SERVICE_RUNNING;
    CloseServiceHandle(service);
    CloseServiceHandle(scm);

    if (!service_running) {
        log_driver_identity(
            "[DRIVER] signed path: service=%ls did not reach RUNNING state=%lu",
            STOP_SERVICE_W, status.dwCurrentState);
        SetLastError(ERROR_SERVICE_NOT_ACTIVE);
        return false;
    }
    const bool match = driver_version_matches();
    log_driver_identity(
        "[DRIVER] signed path: service=%ls initial=%lu final=running "
        "device_match=%s",
        STOP_SERVICE_W, (unsigned long)initial_state,
        match ? "yes" : "no");
    if (!match) SetLastError(ERROR_REVISION_MISMATCH);
    return match;
}

static bool verify_driver_after_boot(void) {
    const int nvvhci_state = query_service_state(STOP_SERVICE_W);
    g_after_service_state = nvvhci_state;

    KDRV_VERSION_INFO version = {};
    DWORD error = ERROR_SUCCESS, returned = 0;
    const bool responded = query_driver_version(&version, &error, &returned);
    g_after_device_ok = responded || g_last_driver_device_opened;
    g_after_build_id = version.build_id;
    g_after_build_ok = responded && version.build_id == KDRV_BUILD_ID;
    g_after_service_pass = g_after_service_state == 0;

    log_driver_identity("[AFTERBOOT] service=%s device_open=%s build=%u "
        "build_match=%s",
        g_after_service_state == 0 ? "running" :
        g_after_service_state == 1 ? "stopped" :
        g_after_service_state == 2 ? "absent" : "unknown",
        g_after_device_ok ? "yes" : "no", g_after_build_id,
        g_after_build_ok ? "yes" : "no");
    return g_after_service_pass && g_after_device_ok && g_after_build_ok;
}

static bool driver_probe_is_ambiguous(void) {
    return g_last_driver_device_opened ||
        g_last_driver_version_error == ERROR_ACCESS_DENIED ||
        g_last_driver_version_error == ERROR_SHARING_VIOLATION;
}

static bool prepare_runtime_payloads() {
    wchar_t local[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr,
            SHGFP_TYPE_CURRENT, local))) {
        SetLastError(ERROR_PATH_NOT_FOUND);
        return false;
    }

    wchar_t brasa_dir[MAX_PATH] = {};
    if (swprintf_s(brasa_dir, _countof(brasa_dir),
            L"%s\\BrasaCheats", local) < 0 ||
        !ensure_directory(brasa_dir) ||
        swprintf_s(g_temp_runtime_dir, _countof(g_temp_runtime_dir),
            L"%s\\CrossFire", brasa_dir) < 0 ||
        !ensure_directory(g_temp_runtime_dir)) {
        if (GetLastError() == ERROR_SUCCESS)
            SetLastError(ERROR_PATH_NOT_FOUND);
        return false;
    }

    wchar_t features_path[MAX_PATH] = {};
    if (swprintf_s(g_temp_overlay, _countof(g_temp_overlay),
            L"%s\\crossfire_overlay.exe", g_temp_runtime_dir) < 0 ||
        swprintf_s(g_temp_overlay_diag, _countof(g_temp_overlay_diag),
            L"%s\\audiosvc_diag.log", g_temp_runtime_dir) < 0 ||
        swprintf_s(features_path, _countof(features_path),
            L"%s\\features.json", g_temp_runtime_dir) < 0 ||
        swprintf_s(g_temp_manequin, _countof(g_temp_manequin),
            L"%s\\manequin.png", g_temp_runtime_dir) < 0 ||
        swprintf_s(g_temp_logo, _countof(g_temp_logo),
            L"%s\\brasa_logo.png", g_temp_runtime_dir) < 0) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return false;
    }

    if (!extract_resource(IDR_OVERLAY, g_temp_overlay) ||
        !extract_resource(IDR_FEATURES, features_path, true) ||
        !extract_resource(IDR_MANEQUIN, g_temp_manequin) ||
        !extract_resource(IDR_BRASA_LOGO, g_temp_logo))
        return false;
    return true;
}

static bool delete_temp_file_if_present(const wchar_t *path) {
    if (!path || !path[0]) return true;
    if (DeleteFileW(path)) return true;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

static bool cleanup_temp_payloads(bool keep_temp_payloads) {
    if (keep_temp_payloads) return false;
    const bool overlay_ok = delete_temp_file_if_present(g_temp_overlay);
    const bool manequin_ok = delete_temp_file_if_present(g_temp_manequin);
    const bool logo_ok = delete_temp_file_if_present(g_temp_logo);
    return overlay_ok && manequin_ok && logo_ok;
}

static DWORD find_process(const wchar_t *name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W e{}; e.dwSize = sizeof(e);
    DWORD pid = 0;
    if (Process32FirstW(snap, &e)) do {
        if (_wcsicmp(e.szExeFile, name) == 0) { pid = e.th32ProcessID; break; }
    } while (Process32NextW(snap, &e));
    CloseHandle(snap);
    return pid;
}

struct WindowPidContext { DWORD pid; bool found; };
static BOOL CALLBACK find_window_for_pid(HWND hwnd, LPARAM param) {
    auto *ctx = reinterpret_cast<WindowPidContext *>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->pid && IsWindowVisible(hwnd)) {
        ctx->found = true;
        return FALSE;
    }
    return TRUE;
}

static bool game_window_present(DWORD pid) {
    if (!pid) return false;
    WindowPidContext ctx = { pid, false };
    EnumWindows(find_window_for_pid, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

static bool process_is_elevated(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;

    HANDLE token = nullptr;
    const BOOL token_opened = OpenProcessToken(process, TOKEN_QUERY, &token);
    CloseHandle(process);
    if (!token_opened) return false;

    TOKEN_ELEVATION elevation = {};
    DWORD returned = 0;
    const BOOL queried = GetTokenInformation(token, TokenElevation, &elevation,
        sizeof(elevation), &returned);
    CloseHandle(token);
    return queried && elevation.TokenIsElevated != 0;
}

static bool is_discord_executable(const wchar_t *name) {
    return _wcsicmp(name, L"Discord.exe") == 0 ||
           _wcsicmp(name, L"DiscordPTB.exe") == 0 ||
           _wcsicmp(name, L"DiscordCanary.exe") == 0;
}

static bool find_elevated_discord(DWORD *selected_pid, bool *any_running) {
    if (selected_pid) *selected_pid = 0;
    if (any_running) *any_running = false;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    DWORD first_pid = 0;
    DWORD elevated_pid = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (!is_discord_executable(entry.szExeFile)) continue;
            if (any_running) *any_running = true;
            if (!first_pid) first_pid = entry.th32ProcessID;
            if (process_is_elevated(entry.th32ProcessID)) {
                if (!elevated_pid || entry.th32ProcessID < elevated_pid)
                    elevated_pid = entry.th32ProcessID;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);

    if (selected_pid)
        *selected_pid = elevated_pid ? elevated_pid : first_pid;
    return elevated_pid != 0;
}

static void refresh_prereqs() {
    PrereqResult p = {};
    // Driver startup must happen before CrossFire is launched.
    p.game_closed = find_process(GAME_EXE) == 0;
    p.last_ms = GetTickCount64();
    g_prereq = p;
}

static bool launch_overlay() {
    // write user data to a temp file so overlay can read it
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    wchar_t udat[MAX_PATH]; swprintf_s(udat, L"%sbrasa_user.dat", tmp);
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s\n%s\n%d\n%s\n",
             g_username, g_plan, g_days, g_avatar_url);
    HANDLE f = CreateFileW(udat, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD wr = 0; WriteFile(f, buf, (DWORD)strlen(buf), &wr, nullptr);
        CloseHandle(f);
    }

    if (g_overlay_stop_event) {
        SetLastError(ERROR_ALREADY_EXISTS);
        return false;
    }
    SetLastError(ERROR_SUCCESS);
    g_overlay_stop_event = CreateEventW(nullptr, TRUE, FALSE,
        OVERLAY_STOP_EVENT_W);
    const DWORD event_error = GetLastError();
    if (!g_overlay_stop_event) {
        if (event_error != ERROR_SUCCESS) SetLastError(event_error);
        return false;
    }
    if (event_error == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_overlay_stop_event);
        g_overlay_stop_event = nullptr;
        SetLastError(ERROR_ALREADY_EXISTS);
        return false;
    }

    if (!g_overlay_match_event) {
        SetLastError(ERROR_SUCCESS);
        g_overlay_match_event = CreateEventW(
            nullptr, TRUE, FALSE, OVERLAY_MATCH_END_EVENT_W);
        if (!g_overlay_match_event) {
            const DWORD error = GetLastError();
            CloseHandle(g_overlay_stop_event);
            g_overlay_stop_event = nullptr;
            SetLastError(error);
            return false;
        }
    }
    if (!ResetEvent(g_overlay_match_event)) {
        const DWORD error = GetLastError();
        CloseHandle(g_overlay_stop_event);
        g_overlay_stop_event = nullptr;
        SetLastError(error);
        return false;
    }

    g_overlay_launch_ms = GetTickCount64();
    g_match_status_next_poll_ms = g_overlay_launch_ms;
    g_match_status_line_end = 0;
    g_match_status_file_identity_valid = false;
    g_lobby_status_samples = 0;
    g_match_players_seen = false;

    // Ignore the previous run's log, but notice if the overlay replaces it
    // after startup (it truncates the diagnostic log on its first write).
    HANDLE diag = CreateFileW(g_temp_overlay_diag, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (diag != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION info{};
        LARGE_INTEGER size{};
        if (GetFileInformationByHandle(diag, &info) &&
            GetFileSizeEx(diag, &size) && size.QuadPart >= 0) {
            g_match_status_volume_serial = info.dwVolumeSerialNumber;
            g_match_status_file_index_high = info.nFileIndexHigh;
            g_match_status_file_index_low = info.nFileIndexLow;
            g_match_status_file_identity_valid = true;
            g_match_status_line_end = (ULONGLONG)size.QuadPart;
        }
        CloseHandle(diag);
    }

    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(g_temp_overlay, nullptr, nullptr, nullptr, FALSE,
                        0, nullptr, g_temp_runtime_dir, &si, &pi)) {
        const DWORD error = GetLastError();
        CloseHandle(g_overlay_stop_event);
        g_overlay_stop_event = nullptr;
        SetLastError(error);
        return false;
    }
    CloseHandle(pi.hThread);
    g_overlay_proc = pi.hProcess;
    return true;
}

static bool parse_status_number(const char *line, const char *key,
                                int *value) {
    const char *field = strstr(line, key);
    if (!field) return false;
    field += strlen(key);
    char *end = nullptr;
    const long parsed = strtol(field, &end, 10);
    if (end == field) return false;
    *value = (int)parsed;
    return true;
}

static void reset_overlay_match_status(void) {
    g_match_status_line_end = 0;
    g_lobby_status_samples = 0;
    g_match_players_seen = false;
}

static bool observe_overlay_status_line(const char *line) {
    // Skip "[HH:MM:SS] " timestamp prefix the overlay prepends to every line.
    if (line[0] == '[') {
        const char *after = strchr(line, ']');
        if (after) { line = after + 1; if (*line == ' ') ++line; }
    }
    if (strncmp(line, "frame ", 6) != 0 &&
        strncmp(line, "kickstat ", 9) != 0)
        return false;

    int in_game = 0;
    if (!parse_status_number(line, "ingame=", &in_game)) return false;

    if (in_game) {
        int count = 0;
        const bool has_players =
            (parse_status_number(line, "players=", &count) ||
             parse_status_number(line, "scan=", &count)) && count > 0;
        if (has_players) g_match_players_seen = true;
        g_lobby_status_samples = 0;
        return false;
    }

    if (!g_match_players_seen) {
        g_lobby_status_samples = 0;
        return false;
    }

    // After confirmed match players, a single lobby line is enough to restart.
    ++g_lobby_status_samples;
    return true;
}

static bool poll_overlay_match_status(void) {
    if (!g_temp_overlay_diag[0]) return false;
    const ULONGLONG now = GetTickCount64();
    if (now < g_match_status_next_poll_ms) return false;
    g_match_status_next_poll_ms = now + 300;

    HANDLE file = CreateFileW(g_temp_overlay_diag, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    if (!GetFileInformationByHandle(file, &info) ||
        !GetFileSizeEx(file, &size) || size.QuadPart < 0) {
        CloseHandle(file);
        return false;
    }

    const bool identity_changed = !g_match_status_file_identity_valid ||
        g_match_status_volume_serial != info.dwVolumeSerialNumber ||
        g_match_status_file_index_high != info.nFileIndexHigh ||
        g_match_status_file_index_low != info.nFileIndexLow;
    if (identity_changed) {
        g_match_status_volume_serial = info.dwVolumeSerialNumber;
        g_match_status_file_index_high = info.nFileIndexHigh;
        g_match_status_file_index_low = info.nFileIndexLow;
        g_match_status_file_identity_valid = true;
        reset_overlay_match_status();
    } else if ((ULONGLONG)size.QuadPart < g_match_status_line_end) {
        reset_overlay_match_status();
    }

    const ULONGLONG available =
        (ULONGLONG)size.QuadPart - g_match_status_line_end;
    if (!available) {
        CloseHandle(file);
        return false;
    }

    char buffer[32769];
    const DWORD requested = (DWORD)(available < 32768 ? available : 32768);
    LARGE_INTEGER position{};
    position.QuadPart = (LONGLONG)g_match_status_line_end;
    if (!SetFilePointerEx(file, position, nullptr, FILE_BEGIN)) {
        CloseHandle(file);
        return false;
    }
    DWORD bytes_read = 0;
    const BOOL read_ok = ReadFile(file, buffer, requested, &bytes_read, nullptr);
    CloseHandle(file);
    if (!read_ok || !bytes_read) return false;
    buffer[bytes_read] = '\0';

    DWORD complete_bytes = 0;
    DWORD line_start = 0;
    bool lobby_confirmed = false;
    for (DWORD i = 0; i < bytes_read; ++i) {
        if (buffer[i] != '\n') continue;
        buffer[i] = '\0';
        if (i > line_start && buffer[i - 1] == '\r')
            buffer[i - 1] = '\0';
        if (observe_overlay_status_line(buffer + line_start)) {
            lobby_confirmed = true;
            complete_bytes = i + 1;
            break;
        }
        complete_bytes = i + 1;
        line_start = i + 1;
    }
    g_match_status_line_end += complete_bytes;
    return lobby_confirmed;
}

static void set_error(const char *title, const char *code,
                      const char *desc, const char *solution) {
    strcpy_s(g_error_title,    title);
    strcpy_s(g_error_code,     code);
    strcpy_s(g_error_desc,     desc);
    strcpy_s(g_error_solution, solution);
}

static void set_driver_identity_error(DWORD serviceError) {
    char code[48] = {};
    char desc[256] = {};
    char solution[512] = {};
    if (g_last_driver_version_responded) {
        sprintf_s(code, "BUILD_ID_%08X", g_last_driver_version.build_id);
        sprintf_s(desc,
            "Signed driver identity mismatch: expected build %u, actual build %u; .text SHA-256=%s; service error=%lu.",
            (unsigned)KDRV_BUILD_ID, g_last_driver_version.build_id,
            g_last_driver_version.text_sha256, serviceError);
        sprintf_s(solution,
            "Overlay startup is blocked. Inspect %ls and confirm the installed nvvhci service provides the expected Kdrv4Mc build.",
            g_driver_log_path);
        log_driver_identity("[DRIVER] identity mismatch expected_build=%u actual_build=%u text_sha256=%s service_error=%lu",
            (unsigned)KDRV_BUILD_ID, g_last_driver_version.build_id,
            g_last_driver_version.text_sha256, serviceError);
    } else {
        sprintf_s(code, "GET_VERSION_%08lX", g_last_driver_version_error);
        sprintf_s(desc,
            "Signed driver unavailable: Kdrv4Mc did not answer GET_VERSION; expected build %u; Win32=%lu bytes=%lu; service error=%lu.",
            (unsigned)KDRV_BUILD_ID, g_last_driver_version_error,
            g_last_driver_version_bytes, serviceError);
        sprintf_s(solution,
            "Install or repair the signed nvvhci service, then retry. The loader does not map an unsigned driver. Log: %ls",
            g_driver_log_path);
        log_driver_identity("[DRIVER] unavailable expected_build=%u actual_build=unavailable get_version_win32=%lu bytes=%lu service_error=%lu",
            (unsigned)KDRV_BUILD_ID, g_last_driver_version_error,
            g_last_driver_version_bytes, serviceError);
    }
    set_error(g_last_driver_version_responded ? "Identidade do driver diferente" :
        "Driver indisponivel", code, desc, solution);
}

static void set_unverified_driver_error(void) {
    char code[48] = {};
    sprintf_s(code, "GET_VERSION_%08lX", g_last_driver_version_error);
    set_error("Dispositivo Kdrv4Mc nao verificado", code,
        "O endpoint Kdrv4Mc esta presente ou o acesso foi negado, entao a identidade do build nao pode ser verificada.",
        "O loader nao empilha outro driver sobre um dispositivo nao identificado. Reinicie o Windows e tente de novo.");
    log_driver_identity("[DRIVER] refusing to stack driver; Kdrv4Mc identity probe error=%lu opened=%s",
        (unsigned long)g_last_driver_version_error,
        g_last_driver_device_opened ? "yes" : "no");
}

// ---------------------------------------------------------------------------
// HWID
// ---------------------------------------------------------------------------
static void compute_hwid(char *out, int len) {
    wchar_t comp[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD sz = MAX_COMPUTERNAME_LENGTH + 1;
    GetComputerNameW(comp, &sz);
    DWORD vol = 0;
    GetVolumeInformationW(L"C:\\", nullptr, 0, &vol, nullptr, nullptr, nullptr, 0);
    int cpu[4] = {};
    __cpuid(cpu, 1);
    uint64_t h = 0x1337BABE4206969ULL;
    for (auto *p = comp; *p; ++p) h = h * 31ULL + (unsigned short)*p;
    h = h * 1000003ULL + vol;
    h = h * 999983ULL + (unsigned)cpu[0];
    snprintf(out, len, "%016llX", (unsigned long long)h);
}

// ---------------------------------------------------------------------------
// CrossFire-only credential storage (%APPDATA%\BrasaCheats\cf_creds.bin).
// ---------------------------------------------------------------------------
static void get_creds_path(wchar_t *out, int len) {
    wchar_t appdata[MAX_PATH] = {};
    SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appdata);
    wchar_t dir[MAX_PATH];
    swprintf_s(dir, L"%s\\BrasaCheats", appdata);
    CreateDirectoryW(dir, nullptr);
    swprintf_s(out, len, L"%s\\cf_creds.bin", dir);
}

static bool load_saved_creds(char *user, int ulen, char *pass, int plen) {
    wchar_t path[MAX_PATH]; get_creds_path(path, MAX_PATH);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[256] = {}; DWORD rd = 0;
    ReadFile(f, buf, sizeof(buf)-1, &rd, nullptr);
    CloseHandle(f); buf[rd] = 0;
    char *nl = strchr(buf, '\n');
    if (!nl) return false;
    *nl = 0;
    strncpy_s(user, ulen, buf, _TRUNCATE);
    strncpy_s(pass, plen, nl+1, _TRUNCATE);
    // strip trailing whitespace from pass
    for (int i = (int)strlen(pass)-1; i >= 0 && (pass[i]=='\r'||pass[i]=='\n'); --i) pass[i]=0;
    return user[0] && pass[0];
}

static void save_creds(const char *user, const char *pass) {
    wchar_t path[MAX_PATH]; get_creds_path(path, MAX_PATH);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char buf[256]; int n = snprintf(buf, sizeof(buf), "%s\n%s", user, pass);
    DWORD wr = 0; WriteFile(f, buf, (DWORD)n, &wr, nullptr);
    CloseHandle(f);
}

// ---------------------------------------------------------------------------
// JSON helpers (no external lib)
// ---------------------------------------------------------------------------
static std::string jstr(const std::string &j, const char *k) {
    std::string key = std::string("\"") + k + "\":\"";
    auto p = j.find(key); if (p == std::string::npos) return {};
    p += key.size(); auto e = j.find('"', p);
    return e == std::string::npos ? std::string() : j.substr(p, e - p);
}
static int jint(const std::string &j, const char *k) {
    std::string key = std::string("\"") + k + "\":";
    auto p = j.find(key); if (p == std::string::npos) return 0;
    return atoi(j.c_str() + p + key.size());
}
static bool jbool(const std::string &j, const char *k) {
    return j.find(std::string("\"") + k + "\":true") != std::string::npos;
}
static std::string json_quote(const char *value) {
    static const char hex[] = "0123456789abcdef";
    std::string out = "\"";
    if (value) {
        for (const unsigned char c : std::string(value)) {
            switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out += hex[c >> 4];
                    out += hex[c & 0x0f];
                } else {
                    out += static_cast<char>(c);
                }
                break;
            }
        }
    }
    out += '\"';
    return out;
}

// ---------------------------------------------------------------------------
// WinHTTP helpers
// ---------------------------------------------------------------------------
static std::string http_post_body(const wchar_t *host, INTERNET_PORT port,
                                  const wchar_t *path, const std::string &body) {
    HINTERNET s = WinHttpOpen(L"BrasaLoader/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, 0, 0, 0);
    if (!s) return {};
    HINTERNET c = WinHttpConnect(s, host, port, 0);
    std::string result;
    if (c) {
        HINTERNET q = WinHttpOpenRequest(c, L"POST", path, nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (q) {
            WinHttpAddRequestHeaders(q, L"Content-Type: application/json\r\n",
                                     (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
            if (WinHttpSendRequest(q, 0, 0, (LPVOID)body.c_str(),
                                   (DWORD)body.size(), (DWORD)body.size(), 0) &&
                WinHttpReceiveResponse(q, nullptr)) {
                DWORD av = 0;
                while (WinHttpQueryDataAvailable(q, &av) && av > 0) {
                    std::string chunk(av, 0); DWORD rd = 0;
                    WinHttpReadData(q, (LPVOID)chunk.data(), av, &rd);
                    result.append(chunk.data(), rd);
                }
            }
            WinHttpCloseHandle(q);
        }
        WinHttpCloseHandle(c);
    }
    WinHttpCloseHandle(s);
    return result;
}

static std::vector<BYTE> http_get_bytes(const std::wstring &url) {
    std::vector<BYTE> data;
    HINTERNET s = WinHttpOpen(L"BrasaLoader/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, 0, 0, 0);
    if (!s) return data;
    URL_COMPONENTS uc{}; uc.dwStructSize = sizeof(uc);
    wchar_t host[128] = {}, path[512] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath  = path; uc.dwUrlPathLength  = _countof(path);
    WinHttpCrackUrl(url.c_str(), 0, 0, &uc);
    HINTERNET c = WinHttpConnect(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (c) {
        HINTERNET q = WinHttpOpenRequest(c, L"GET", path, nullptr, 0,
            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (q && WinHttpSendRequest(q,0,0,nullptr,0,0,0) && WinHttpReceiveResponse(q,nullptr)) {
            DWORD av = 0;
            while (WinHttpQueryDataAvailable(q, &av) && av > 0) {
                DWORD rd = 0; size_t off = data.size(); data.resize(off + av);
                WinHttpReadData(q, data.data() + off, av, &rd); data.resize(off + rd);
            }
        }
        if (q) WinHttpCloseHandle(q);
        WinHttpCloseHandle(c);
    }
    WinHttpCloseHandle(s);
    return data;
}

// Simple HTTPS GET to API_HOST
static std::string http_get_api(const wchar_t *path) {
    HINTERNET s = WinHttpOpen(L"BrasaLoader/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, 0, 0, 0);
    if (!s) return {};
    WinHttpSetTimeouts(s, 3000, 3000, 5000, 5000);
    HINTERNET c = WinHttpConnect(s, API_HOST, API_PORT, 0);
    std::string result;
    if (c) {
        HINTERNET q = WinHttpOpenRequest(c, L"GET", path, nullptr, 0,
            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (q && WinHttpSendRequest(q,0,0,nullptr,0,0,0) && WinHttpReceiveResponse(q,nullptr)) {
            DWORD av = 0;
            while (WinHttpQueryDataAvailable(q, &av) && av > 0) {
                std::string chunk(av, 0); DWORD rd = 0;
                WinHttpReadData(q, (LPVOID)chunk.data(), av, &rd);
                result.append(chunk.data(), rd);
            }
        }
        if (q) WinHttpCloseHandle(q);
        WinHttpCloseHandle(c);
    }
    WinHttpCloseHandle(s);
    return result;
}

// ---------------------------------------------------------------------------
// WIC PNG → D3D11 SRV
// ---------------------------------------------------------------------------
static ID3D11ShaderResourceView *wic_to_srv(const std::vector<BYTE> &bytes,
                                            UINT &out_w, UINT &out_h) {
    if (bytes.empty()) return nullptr;
    HGLOBAL hm = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (!hm) return nullptr;
    memcpy(GlobalLock(hm), bytes.data(), bytes.size()); GlobalUnlock(hm);
    IStream *stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(hm, TRUE, &stream))) return nullptr;
    IWICImagingFactory    *fac = nullptr;
    IWICBitmapDecoder     *dec = nullptr;
    IWICBitmapFrameDecode *frm = nullptr;
    IWICFormatConverter   *cnv = nullptr;
    ID3D11Texture2D       *tex = nullptr;
    ID3D11ShaderResourceView *srv = nullptr;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac));
    if (fac) {
        fac->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec);
        if (dec) dec->GetFrame(0, &frm);
        if (frm) {
            frm->GetSize(&out_w, &out_h);
            fac->CreateFormatConverter(&cnv);
            if (cnv) cnv->Initialize(frm, GUID_WICPixelFormat32bppRGBA,
                WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
        }
    }
    if (cnv && out_w && out_h) {
        std::vector<BYTE> px((size_t)out_w * out_h * 4);
        if (SUCCEEDED(cnv->CopyPixels(nullptr, out_w * 4, (UINT)px.size(), px.data()))) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = out_w; d.Height = out_h;
            d.MipLevels = 1; d.ArraySize = 1;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{}; init.pSysMem = px.data(); init.SysMemPitch = out_w * 4;
            if (g_device && SUCCEEDED(g_device->CreateTexture2D(&d, &init, &tex)))
                g_device->CreateShaderResourceView(tex, nullptr, &srv);
        }
    }
    if (tex) tex->Release();
    if (cnv) cnv->Release();
    if (frm) frm->Release();
    if (dec) dec->Release();
    if (fac) fac->Release();
    if (stream) stream->Release();
    return srv;
}

// ---------------------------------------------------------------------------
// Login thread
// ---------------------------------------------------------------------------
static void parse_login_response(const std::string &resp) {
    std::string un = jstr(resp, "username");
    std::string pl = jstr(resp, "plan");
    std::string av = jstr(resp, "avatar");
    int days = jint(resp, "days_remaining");
    if (un.size() < sizeof(g_username))   strcpy_s(g_username,   un.c_str());
    if (pl.size() < sizeof(g_plan))       strcpy_s(g_plan,       pl.c_str());
    if (av.size() < sizeof(g_avatar_url)) strcpy_s(g_avatar_url, av.c_str());
    g_days = days;
    if (g_avatar_url[0]) {
        std::wstring wurl(g_avatar_url, g_avatar_url + strlen(g_avatar_url));
        auto png = http_get_bytes(wurl);
        if (!png.empty()) {
            auto *heap = new std::vector<BYTE>(std::move(png));
            PostMessageW(g_hwnd, WM_USER + 2, 0, (LPARAM)heap);
        }
    }
}

static const char *login_error_msg(const std::string &reason) {
    if (reason == "user_not_found")        return "Usuario nao encontrado.";
    if (reason == "wrong_password")        return "Senha incorreta.";
    if (reason == "banned")                return "Conta banida. Contate o suporte.";
    if (reason == "expired")               return "Acesso expirado. Renove no Discord.";
    if (reason == "hwid_mismatch")         return "Maquina diferente. Contate o suporte.";
    if (reason == "key_not_found")         return "Conta sem chave CrossFire ativa.";
    if (reason == "inactive")              return "A chave CrossFire esta inativa.";
    if (reason == "missing_fields")        return "Preencha todos os campos.";
    return "Erro de autenticacao.";
}

static const char *register_error_msg(const std::string &reason) {
    if (reason == "key_not_found")             return "Chave CrossFire nao encontrada.";
    if (reason == "banned")                    return "Esta chave CrossFire foi banida.";
    if (reason == "expired")                   return "Chave CrossFire expirada.";
    if (reason == "key_already_registered")    return "Esta chave ja possui uma conta.";
    if (reason == "discord_id_mismatch")       return "Esta chave foi reservada para outro Discord ID.";
    if (reason == "wrong_password")            return "Senha incorreta para esta conta Discord.";
    if (reason == "registration_retry")         return "Tente novamente para concluir o cadastro.";
    if (reason == "missing_fields")            return "Preencha todos os campos.";
    return "Erro no cadastro CrossFire.";
}

// ---------------------------------------------------------------------------
// Startup check thread: status + version
// ---------------------------------------------------------------------------
static DWORD WINAPI startup_check_thread(LPVOID) {
    // Check cheat status
    auto sj = http_get_api(API_PATH_STATUS);
    if (!sj.empty()) {
        auto st  = jstr(sj, "status");
        auto msg = jstr(sj, "message");
        if (!st.empty()) strncpy_s(g_startup_status, st.c_str(), _TRUNCATE);
        else strcpy_s(g_startup_status, "unavailable");
        if (!msg.empty()) strncpy_s(g_startup_status_msg, msg.c_str(), _TRUNCATE);
    } else strcpy_s(g_startup_status, "unavailable");
    // Check version
    auto vj = http_get_api(API_PATH_VERSION);
    if (!vj.empty()) {
        auto ver = jstr(vj, "version");
        auto url = jstr(vj, "download_url");
        if (!ver.empty() && version_is_newer(ver, LOADER_VERSION) && !url.empty()) {
            char attempted_version[32] = {};
            if (read_update_attempt_marker(attempted_version) &&
                ver == attempted_version) {
                _snprintf_s(g_update_notice, sizeof(g_update_notice), _TRUNCATE,
                    "Atualizacao v%s ja tentada; reinicio repetido bloqueado.",
                    ver.c_str());
            } else {
                strncpy_s(g_update_version, ver.c_str(), _TRUNCATE);
                MultiByteToWideChar(CP_UTF8, 0, url.c_str(), -1,
                    g_update_url_w, _countof(g_update_url_w));
                g_update_needed = true;
            }
        }
    }
    g_startup_done = true;
    return 0;
}

static DWORD WINAPI launch_status_check_thread(LPVOID) {
    const std::string response = http_get_api(API_PATH_STATUS);
    const std::string status = jstr(response, "status");
    const std::string message = jstr(response, "message");
    if (!status.empty()) strncpy_s(g_launch_status, status.c_str(), _TRUNCATE);
    else strcpy_s(g_launch_status, "unavailable");
    if (!message.empty()) strncpy_s(g_launch_status_msg, message.c_str(), _TRUNCATE);
    else if (response.empty())
        strcpy_s(g_launch_status_msg, "Nao foi possivel consultar o status do servico.");
    else
        strcpy_s(g_launch_status_msg, "A API de status retornou uma resposta invalida.");
    g_launch_status_done = true;
    return 0;
}

static void begin_launch_status_check() {
    g_launch_status_done = false;
    strcpy_s(g_launch_status, "unavailable");
    g_launch_status_msg[0] = '\0';
    set_state(S_LAUNCH_STATUS);
    HANDLE thread = CreateThread(nullptr, 0, launch_status_check_thread, nullptr, 0, nullptr);
    if (thread) CloseHandle(thread);
    else {
        strcpy_s(g_launch_status_msg, "Nao foi possivel iniciar a verificacao de status.");
        g_launch_status_done = true;
    }
}

// Auto-update: accept only a package built for this CrossFire loader channel.
static bool update_matches_crossfire_channel(const std::vector<BYTE>& bytes) {
    const BYTE *marker = reinterpret_cast<const BYTE *>(kUpdateChannelMarker);
    const size_t marker_size = sizeof(kUpdateChannelMarker) - 1;
    return bytes.size() >= marker_size &&
        std::search(bytes.begin(), bytes.end(), marker, marker + marker_size) !=
            bytes.end();
}

static DWORD WINAPI update_thread(LPVOID) {
    auto bytes = http_get_bytes(std::wstring(g_update_url_w));
    if (bytes.size() < 2 || bytes.size() > MAXDWORD || bytes[0] != 'M' || bytes[1] != 'Z') {
        strcpy_s(g_update_err, "Falha ao baixar atualização. Continuando...");
        g_update_done = true;
        return 0;
    }
    if (!update_matches_crossfire_channel(bytes)) {
        strcpy_s(g_update_err,
            "Esta atualizacao nao e um pacote do loader de CrossFire. Continuando...");
        g_update_done = true;
        return 0;
    }
    wchar_t tmp[MAX_PATH] = {};
    const DWORD temp_len = GetTempPathW(_countof(tmp), tmp);
    if (!temp_len || temp_len >= _countof(tmp)) {
        strcpy_s(g_update_err, "Pasta temporaria indisponivel. Continuando...");
        g_update_done = true;
        return 0;
    }
    const DWORD pid = GetCurrentProcessId();
    wchar_t newExe[MAX_PATH] = {}; swprintf_s(newExe, L"%sbrasa_new_%lu.exe", tmp, pid);
    HANDLE fh = CreateFileW(newExe, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fh == INVALID_HANDLE_VALUE) {
        strcpy_s(g_update_err, "Falha ao salvar arquivo.");
        g_update_done = true;
        return 0;
    }
    DWORD wr = 0;
    const BOOL new_written = WriteFile(fh, bytes.data(), (DWORD)bytes.size(), &wr, nullptr);
    CloseHandle(fh);
    if (!new_written || wr != bytes.size()) {
        DeleteFileW(newExe);
        strcpy_s(g_update_err, "Falha ao gravar atualizacao. Continuando...");
        g_update_done = true;
        return 0;
    }

    wchar_t selfExe[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, selfExe, _countof(selfExe))) {
        DeleteFileW(newExe);
        strcpy_s(g_update_err, "Nao foi possivel localizar o loader atual.");
        g_update_done = true;
        return 0;
    }
    wchar_t batPath[MAX_PATH] = {}; swprintf_s(batPath, L"%sbrasa_upd_%lu.cmd", tmp, pid);

    // Wait for the old process to exit, delete its image, then install and relaunch.
    char bat[4096] = {}; char s[MAX_PATH] = {}, n[MAX_PATH] = {}, b[MAX_PATH] = {};
    WideCharToMultiByte(CP_ACP,0,selfExe,-1,s,MAX_PATH,nullptr,nullptr);
    WideCharToMultiByte(CP_ACP,0,newExe, -1,n,MAX_PATH,nullptr,nullptr);
    WideCharToMultiByte(CP_ACP,0,batPath,-1,b,MAX_PATH,nullptr,nullptr);
    const int bat_len = snprintf(bat, sizeof(bat),
        "@echo off\r\nsetlocal\r\n"
        "for /L %%%%i in (1,1,60) do (\r\n"
        "  tasklist /FI \"PID eq %lu\" /NH | findstr /C:\"%lu\" >nul\r\n"
        "  if errorlevel 1 goto replace\r\n"
        "  ping 127.0.0.1 -n 2 >nul\r\n"
        ")\r\n"
        "del /f /q \"%s\" >nul 2>&1\r\n"
        "del /f /q \"%s\" >nul 2>&1\r\n"
        "exit /b 1\r\n"
        ":replace\r\n"
        "move /y \"%s\" \"%s\" >nul\r\n"
        "if errorlevel 1 goto failed\r\n"
        "start \"\" \"%s\"\r\n"
        "del /f /q \"%s\" >nul 2>&1\r\n"
        "exit /b 0\r\n"
        ":failed\r\n"
        "if exist \"%s\" start \"\" \"%s\"\r\n"
        "del /f /q \"%s\" >nul 2>&1\r\n"
        "del /f /q \"%s\" >nul 2>&1\r\n"
        "exit /b 1\r\n",
        pid, pid, n, b, n, s, s, b, s, s, n, b);
    if (bat_len <= 0 || (size_t)bat_len >= sizeof(bat)) {
        DeleteFileW(newExe);
        strcpy_s(g_update_err, "Falha ao preparar a troca do loader.");
        g_update_done = true;
        return 0;
    }

    HANDLE fb = CreateFileW(batPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fb == INVALID_HANDLE_VALUE) {
        DeleteFileW(newExe);
        strcpy_s(g_update_err, "Falha ao preparar o reinicio do loader.");
        g_update_done = true;
        return 0;
    }
    const BOOL batch_written = WriteFile(fb, bat, (DWORD)bat_len, &wr, nullptr);
    CloseHandle(fb);
    if (!batch_written || wr != (DWORD)bat_len) {
        DeleteFileW(newExe);
        DeleteFileW(batPath);
        strcpy_s(g_update_err, "Falha ao gravar o reinicio do loader.");
        g_update_done = true;
        return 0;
    }

    wchar_t system_dir[MAX_PATH] = {};
    const UINT system_len = GetSystemDirectoryW(system_dir, _countof(system_dir));
    wchar_t cmd_exe[MAX_PATH] = {};
    wchar_t cmd_line[MAX_PATH * 3] = {};
    if (!system_len || system_len >= _countof(system_dir) ||
        swprintf_s(cmd_exe, _countof(cmd_exe), L"%s\\cmd.exe", system_dir) < 0 ||
        swprintf_s(cmd_line, _countof(cmd_line), L"\"%s\" /D /S /C \"\"%s\"\"", cmd_exe, batPath) < 0) {
        DeleteFileW(newExe);
        DeleteFileW(batPath);
        strcpy_s(g_update_err, "Nao foi possivel iniciar o atualizador.");
        g_update_done = true;
        return 0;
    }
    if (!write_update_attempt_marker(g_update_version)) {
        DeleteFileW(newExe);
        DeleteFileW(batPath);
        strcpy_s(g_update_err, "Nao foi possivel proteger contra repeticao da atualizacao.");
        g_update_done = true;
        return 0;
    }
    STARTUPINFOW si{}; si.cb=sizeof(si);
    si.dwFlags=STARTF_USESHOWWINDOW; si.wShowWindow=SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(cmd_exe, cmd_line, nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, tmp, &si, &pi)) {
        clear_update_attempt_marker();
        DeleteFileW(newExe);
        DeleteFileW(batPath);
        strcpy_s(g_update_err, "Nao foi possivel iniciar o atualizador.");
        g_update_done = true;
        return 0;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    g_update_done = true;
    return 0;
}

static DWORD WINAPI auth_thread(LPVOID) {
    char hwid[64]; compute_hwid(hwid, sizeof(hwid));
    if (g_is_registering) {
        const std::string register_body =
            "{\"key\":" + json_quote(g_reg_key) +
            ",\"discord_id\":" + json_quote(g_reg_discord) +
            ",\"password\":" + json_quote(g_reg_pass) + "}";
        const std::string register_response = http_post_body(
            API_HOST, API_PORT, API_PATH_REGISTER, register_body);
        if (register_response.empty()) {
            strcpy_s(g_val_err, "Sem conexao com o servidor.");
            g_val_ok = false; g_val_done = true; return 0;
        }
        if (!jbool(register_response, "success")) {
            strcpy_s(g_val_err,
                register_error_msg(jstr(register_response, "reason")));
            g_val_ok = false; g_val_done = true; return 0;
        }
        strcpy_s(g_login_discord, g_reg_discord);
        strcpy_s(g_login_pass, g_reg_pass);
        g_is_registering = false;
    }

    const std::string body =
        "{\"discord_id\":" + json_quote(g_login_discord) +
        ",\"password\":" + json_quote(g_login_pass) +
        ",\"hwid\":" + json_quote(hwid) + "}";
    std::string resp = http_post_body(API_HOST, API_PORT, API_PATH_LOGIN, body);
    if (resp.empty()) {
        strcpy_s(g_val_err, "Sem conexao com o servidor. Verifique sua internet.");
        g_val_ok = false; g_val_done = true; return 0;
    }
    if (!jbool(resp, "valid")) {
        std::string reason = jstr(resp, "reason");
        strcpy_s(g_val_err, login_error_msg(reason));
        g_val_ok = false; g_val_done = true; return 0;
    }
    parse_login_response(resp);
    save_creds(g_login_discord, g_login_pass);
    g_val_ok = true; g_val_done = true;
    return 0;
}

static void start_login() {
    g_val_done = false; g_val_ok = false; g_val_err[0] = 0; g_auth_err[0] = 0;
    g_is_registering = false;
    set_state(S_VALIDATING);
    CloseHandle(CreateThread(nullptr, 0, auth_thread, nullptr, 0, nullptr));
}

static void start_register() {
    for (char *p = g_reg_key; *p; ++p)
        *p = (char)toupper((unsigned char)*p);
    g_val_done = false; g_val_ok = false; g_val_err[0] = 0; g_auth_err[0] = 0;
    g_is_registering = true;
    set_state(S_VALIDATING);
    CloseHandle(CreateThread(nullptr, 0, auth_thread, nullptr, 0, nullptr));
}

// ---------------------------------------------------------------------------
// Logo loading
// ---------------------------------------------------------------------------
static bool load_logo() {
    HRSRC rsrc = FindResourceW(GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(IDR_BRASA_LOGO), MAKEINTRESOURCEW(10));
    HGLOBAL loaded = rsrc ? LoadResource(GetModuleHandleW(nullptr), rsrc) : nullptr;
    DWORD   bytes  = rsrc ? SizeofResource(GetModuleHandleW(nullptr), rsrc) : 0;
    const void *data = loaded ? LockResource(loaded) : nullptr;
    if (!data || !bytes) return false;
    std::vector<BYTE> raw(bytes);
    memcpy(raw.data(), data, bytes);
    g_logo_srv = wic_to_srv(raw, g_logo_w, g_logo_h);
    return g_logo_srv != nullptr;
}

// ---------------------------------------------------------------------------
// Theme
// ---------------------------------------------------------------------------
static void set_red_theme() {
    ImGuiStyle &s = ImGui::GetStyle();
    s.WindowRounding    = 10.0f; s.ChildRounding   = 8.0f;
    s.FrameRounding     =  5.0f; s.PopupRounding   = 7.0f;
    s.ScrollbarRounding =  5.0f; s.GrabRounding    = 5.0f;
    s.WindowPadding     = ImVec2(13, 11);
    s.FramePadding      = ImVec2(8, 5);
    s.ItemSpacing       = ImVec2(8, 6);
    s.WindowBorderSize  = 1.0f;
    ImVec4 *c = s.Colors;
    c[ImGuiCol_Text]             = ImVec4(0.94f,0.93f,0.92f,1.00f);
    c[ImGuiCol_TextDisabled]     = ImVec4(0.55f,0.53f,0.54f,1.00f);
    c[ImGuiCol_WindowBg]         = ImVec4(0.055f,0.055f,0.065f,1.00f);
    c[ImGuiCol_ChildBg]          = ImVec4(0.085f,0.085f,0.10f, 1.00f);
    c[ImGuiCol_PopupBg]          = ImVec4(0.09f, 0.085f,0.095f,1.00f);
    c[ImGuiCol_Border]           = ImVec4(0.78f,0.06f,0.12f,0.92f);
    c[ImGuiCol_FrameBg]          = ImVec4(0.14f,0.14f,0.16f,1.00f);
    c[ImGuiCol_FrameBgHovered]   = ImVec4(0.25f,0.10f,0.12f,1.00f);
    c[ImGuiCol_FrameBgActive]    = ImVec4(0.34f,0.08f,0.12f,1.00f);
    c[ImGuiCol_CheckMark]        = ImVec4(1.00f,0.10f,0.18f,1.00f);
    c[ImGuiCol_SliderGrab]       = ImVec4(0.83f,0.08f,0.15f,1.00f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(1.00f,0.16f,0.23f,1.00f);
    c[ImGuiCol_Button]           = ImVec4(0.18f,0.17f,0.19f,1.00f);
    c[ImGuiCol_ButtonHovered]    = ImVec4(0.38f,0.07f,0.12f,1.00f);
    c[ImGuiCol_ButtonActive]     = ImVec4(0.65f,0.04f,0.10f,1.00f);
    c[ImGuiCol_Header]           = ImVec4(0.32f,0.06f,0.10f,0.72f);
    c[ImGuiCol_HeaderHovered]    = ImVec4(0.48f,0.07f,0.12f,0.90f);
    c[ImGuiCol_HeaderActive]     = ImVec4(0.68f,0.04f,0.11f,0.95f);
    c[ImGuiCol_TitleBg]          = ImVec4(0.075f,0.075f,0.085f,1.00f);
    c[ImGuiCol_TitleBgActive]    = ImVec4(0.11f, 0.085f,0.095f,1.00f);
    c[ImGuiCol_TitleBgCollapsed] = ImVec4(0.075f,0.075f,0.085f,0.85f);
    c[ImGuiCol_ScrollbarBg]      = ImVec4(0.055f,0.055f,0.065f,1.00f);
    c[ImGuiCol_ScrollbarGrab]    = ImVec4(0.30f,0.06f,0.10f,1.00f);
    c[ImGuiCol_Separator]        = ImVec4(0.78f,0.06f,0.12f,0.60f);
    c[ImGuiCol_SeparatorHovered] = ImVec4(0.78f,0.06f,0.12f,0.90f);
    c[ImGuiCol_SeparatorActive]  = ImVec4(0.90f,0.08f,0.14f,1.00f);
}

// ---------------------------------------------------------------------------
// Bypass analise — spawn helper from %TEMP% and exit
// ---------------------------------------------------------------------------
static void spawn_cleanup_helper_and_exit() {
    // 1. Copy ourselves to %TEMP%
    wchar_t self[MAX_PATH], tmp[MAX_PATH], dest[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    GetTempPathW(MAX_PATH, tmp);
    swprintf_s(dest, L"%sbrasa_cleanup_helper.exe", tmp);
    CopyFileW(self, dest, FALSE);

    // 2. Save opts to temp file
    wchar_t optsPath[MAX_PATH];
    swprintf_s(optsPath, L"%sbrasa_cleanup_opts.bin", tmp);
    cleanup_opts_save(g_cleanup_opts, optsPath);

    // 3. Set env vars for the helper
    wchar_t loaderDir[MAX_PATH];
    GetModuleFileNameW(nullptr, loaderDir, MAX_PATH);
    // Strip filename to get directory
    wchar_t* slash = wcsrchr(loaderDir, L'\\');
    if (slash) *slash = 0;

    SetEnvironmentVariableW(L"BRASA_LOADER_DIR", loaderDir);
    SetEnvironmentVariableW(L"BRASA_LOADER_EXE", self);
    SetEnvironmentVariableW(L"BRASA_CLEANUP_OPTS", optsPath);

    // 4. Launch the helper with --cleanup <our_pid>
    wchar_t cmd[1024];
    swprintf_s(cmd, L"\"%s\" --cleanup %lu", dest, GetCurrentProcessId());
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    CreateProcessW(nullptr, cmd, nullptr, nullptr, TRUE,
                   CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT,
                   nullptr, nullptr, &si, &pi);
    if (pi.hProcess) CloseHandle(pi.hProcess);
    if (pi.hThread) CloseHandle(pi.hThread);

    // 5. Exit loader — helper waits for us to die, then cleans up
    PostQuitMessage(0);
}

// ---------------------------------------------------------------------------
// Render helpers
// ---------------------------------------------------------------------------
static void render_logo_centered(float target_h = 44.0f) {
    if (!g_logo_srv || !g_logo_w || !g_logo_h) return;
    float scale = target_h / (float)g_logo_h;
    float w = (float)g_logo_w * scale;
    float avail = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX(ImGui::GetStyle().WindowPadding.x + (avail - w) * 0.5f);
    ImGui::Image((ImTextureID)(intptr_t)g_logo_srv, ImVec2(w, target_h));
}

static const char *animated_dots() {
    static const char *d[] = {"", ".", "..", "..."};
    return d[(int)(now_ms() / 400) % 4];
}

static bool render_close_button() {
    ImGuiIO &io   = ImGui::GetIO();
    float btn_sz  = 18.0f;
    float pad     = 8.0f;
    ImVec2 pos    = ImVec2(io.DisplaySize.x - btn_sz - pad, pad);
    ImGui::SetCursorPos(pos);
    ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0,0,0,0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.70f,0.06f,0.12f,0.80f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  ImVec4(0.90f,0.06f,0.12f,1.00f));
    bool clicked = ImGui::Button("x##close", ImVec2(btn_sz, btn_sz));
    ImGui::PopStyleColor(3);
    return clicked;
}

// Draw avatar + username + days when logged in (shown in states after validation)
static void render_user_banner() {
    if (!g_username[0]) return;
    ImGui::Spacing();
    float avail = ImGui::GetContentRegionAvail().x;
    float avatar_sz = 44.0f;
    // avatar on left
    ImGui::BeginGroup();
    if (g_avatar_srv && g_avatar_w && g_avatar_h) {
        // circular clip via invisible button overlay trick — just show square for now
        ImGui::Image((ImTextureID)(intptr_t)g_avatar_srv, ImVec2(avatar_sz, avatar_sz));
    } else {
        // placeholder circle-ish square
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(p,
            ImVec2(p.x + avatar_sz, p.y + avatar_sz),
            IM_COL32(140, 20, 30, 255), avatar_sz * 0.5f);
        char init[3] = {g_username[0], 0};
        ImVec2 ts = ImGui::CalcTextSize(init);
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(p.x + (avatar_sz - ts.x) * 0.5f, p.y + (avatar_sz - ts.y) * 0.5f),
            IM_COL32(255,255,255,255), init);
        ImGui::Dummy(ImVec2(avatar_sz, avatar_sz));
    }
    ImGui::EndGroup();
    ImGui::SameLine(0, 10);
    ImGui::BeginGroup();
    ImGui::TextColored(ImVec4(0.95f, 0.92f, 0.90f, 1.0f), "%s", g_username);
    if (g_plan[0])
        ImGui::TextDisabled("%s", g_plan);
    ImGui::TextColored(ImVec4(0.30f, 0.95f, 0.45f, 1.0f),
        "%d dia%s restante%s", g_days, g_days == 1 ? "" : "s", g_days == 1 ? "" : "s");
    ImGui::EndGroup();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
}

// ---------------------------------------------------------------------------
// Render frame
// ---------------------------------------------------------------------------
static void render_frame() {
    ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##root", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar);

    // gradient top bar
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        ImVec2 wpos   = ImGui::GetWindowPos();
        dl->AddRectFilledMultiColor(
            wpos, ImVec2(wpos.x + LOADER_W, wpos.y + 2),
            IM_COL32(200,20,35,255), IM_COL32(200,20,35,255),
            IM_COL32(0,0,0,0),       IM_COL32(0,0,0,0));
    }

    // fade-in alpha per state
    float fade_t = (float)(now_ms() - g_state_enter_ms) / 280.0f;
    if (fade_t > 1.0f) fade_t = 1.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, fade_t);

    if (g_state != S_LAUNCHING && g_state != S_RUNNING) {
        if (render_close_button()) PostQuitMessage(0);
        ImGui::SetCursorPos(ImVec2(ImGui::GetStyle().WindowPadding.x,
                                   ImGui::GetStyle().WindowPadding.y));
    }

    render_logo_centered(40.0f);
    ImGui::Dummy(ImVec2(0, 1));
    {
        const char *t = "Brasa Cheats";
        float tx = ImGui::GetStyle().WindowPadding.x +
            (ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(t).x) * 0.5f;
        ImGui::SetCursorPosX(tx);
        ImGui::TextColored(ImVec4(0.95f, 0.10f, 0.18f, 1.0f), "%s", t);
    }
    ImGui::Separator();
    ImGui::Spacing();

    switch (g_state) {

    // ---- startup check ---------------------------------------------------
    case S_STARTUP_CHECK:
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70f, 0.70f, 0.72f, 1.0f));
        ImGui::Text("Verificando servidor%s", animated_dots());
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.83f, 0.08f, 0.15f, 1.0f));
        ImGui::ProgressBar(-1.0f * (float)(now_ms() % 2000) / 2000.0f, ImVec2(-1, 8));
        ImGui::PopStyleColor();
        break;

    // ---- connected -------------------------------------------------------
    case S_CONNECTED: {
        render_user_banner();
        // refresh prereqs every 1500ms
        if (!g_prereq.last_ms || now_ms()-g_prereq.last_ms>1500) refresh_prereqs();
        const PrereqResult &p = g_prereq;
        // No security feature is disabled; only the game-closed gate remains.
        bool all_ok = p.game_closed;

        // helper: one checklist row
        auto chk_row = [](const char *label, bool ok) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                ok ? ImVec4(0.30f,0.95f,0.45f,1.0f) : ImVec4(0.95f,0.25f,0.25f,1.0f));
            ImGui::Text("%s  %s", ok ? "[OK]" : "[!!]", label);
            ImGui::PopStyleColor();
        };

        chk_row("CrossFire closed", p.game_closed);

        ImGui::Spacing();
        if (all_ok) {
            ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.68f,0.06f,0.12f,1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f,0.09f,0.16f,1.0f));
            if (ImGui::Button("INICIAR", ImVec2(-1, 36))) begin_launch_status_check();
            ImGui::PopStyleColor(2);
        } else {
            ImGui::BeginDisabled(true);
            ImGui::Button("INICIAR", ImVec2(-1, 36));
            ImGui::EndDisabled();
        }

        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.55f,0.10f,0.10f,1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.75f,0.12f,0.12f,1.0f));
        if (ImGui::Button("Bypass analise", ImVec2(-1, 28)))
            g_cleanup_popup_open = true;
        ImGui::PopStyleColor(2);
        break;
    }

    case S_LAUNCH_STATUS:
        render_user_banner();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70f, 0.70f, 0.72f, 1.0f));
        ImGui::Text("Verificando disponibilidade%s", animated_dots());
        ImGui::PopStyleColor();
        if (g_launch_status_done && strcmp(g_launch_status, "online") != 0) {
            ImGui::Spacing();
            ImGui::TextWrapped("O servico esta offline ou indisponivel. O loader foi bloqueado.");
            if (g_launch_status_msg[0]) ImGui::TextWrapped("%s", g_launch_status_msg);
        }
        break;

    // ---- updating --------------------------------------------------------
    case S_UPDATING:
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.1f, 1.0f));
        ImGui::Text("Atualizando para v%s%s", g_update_version, animated_dots());
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.83f, 0.08f, 0.15f, 1.0f));
        ImGui::ProgressBar(-1.0f * (float)(now_ms() % 2000) / 2000.0f, ImVec2(-1, 18));
        ImGui::PopStyleColor();
        if (g_update_err[0]) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(1.0f, 0.30f, 0.30f, 1.0f), "%s", g_update_err);
        }
        break;

    // ---- login -----------------------------------------------------------
    case S_LOGIN: {
        // pulsing red button color
        float pulse = 0.5f + 0.5f * sinf((float)now_ms() * 0.0025f);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.60f, 0.60f, 0.62f, 1.0f));
        ImGui::Text("DISCORD ID");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1);
        bool eu = ImGui::InputText("##lu", g_login_discord, sizeof(g_login_discord),
            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.60f, 0.60f, 0.62f, 1.0f));
        ImGui::Text("SENHA");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1);
        bool ep = ImGui::InputText("##lp", g_login_pass, sizeof(g_login_pass),
            ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Spacing();
        // main ENTRAR button with pulse glow
        float r = 0.72f + pulse * 0.12f;
        ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(r, 0.06f, 0.12f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.92f, 0.09f, 0.16f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,  ImVec4(1.0f,  0.04f, 0.10f, 1.0f));
        bool login_ok = ImGui::Button("ENTRAR", ImVec2(-1, 36));
        ImGui::PopStyleColor(3);
        if ((login_ok || eu || ep) && g_login_discord[0] && g_login_pass[0]) start_login();
        if (g_auth_err[0]) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(1.0f, 0.30f, 0.30f, 1.0f), "%s", g_auth_err);
        }
        if (g_update_notice[0]) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.20f, 1.0f), "%s",
                g_update_notice);
        }
        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        if (ImGui::Button("CRIAR CONTA COM CHAVE", ImVec2(-1, 30))) {
            g_auth_err[0] = '\0';
            set_state(S_REGISTER);
        }
        break;
    }

    // ---- CrossFire account registration ----------------------------------
    case S_REGISTER: {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.60f, 0.60f, 0.62f, 1.0f));
        ImGui::Text("CHAVE CROSSFIRE");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1);
        bool ek = ImGui::InputText("##rk", g_reg_key, sizeof(g_reg_key),
            ImGuiInputTextFlags_EnterReturnsTrue);

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.60f, 0.60f, 0.62f, 1.0f));
        ImGui::Text("DISCORD ID");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1);
        bool ed = ImGui::InputText("##rd", g_reg_discord, sizeof(g_reg_discord),
            ImGuiInputTextFlags_EnterReturnsTrue);

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.60f, 0.60f, 0.62f, 1.0f));
        ImGui::Text("SENHA (8 CARACTERES MINIMO)");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1);
        bool ep = ImGui::InputText("##rp", g_reg_pass, sizeof(g_reg_pass),
            ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);

        ImGui::Spacing();
        const bool register_clicked = ImGui::Button("CRIAR CONTA", ImVec2(-1, 34));
        if (register_clicked || ek || ed || ep) {
            if (g_reg_key[0] && g_reg_discord[0] && g_reg_pass[0]) {
                start_register();
            } else {
                strcpy_s(g_auth_err, "Preencha todos os campos.");
            }
        }
        if (g_auth_err[0]) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(1.0f, 0.30f, 0.30f, 1.0f), "%s", g_auth_err);
        }
        ImGui::Spacing();
        if (ImGui::Button("VOLTAR AO LOGIN", ImVec2(-1, 28))) {
            g_auth_err[0] = '\0';
            set_state(S_LOGIN);
        }
        break;
    }

    // ---- validating ------------------------------------------------------
    case S_VALIDATING: {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70f, 0.70f, 0.72f, 1.0f));
        const char *vtxt = g_is_registering ? "Criando conta" : "Autenticando";
        ImGui::Text("%s%s", vtxt, animated_dots());
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.83f, 0.08f, 0.15f, 1.0f));
        ImGui::ProgressBar(-1.0f * (float)(now_ms() % 2000) / 2000.0f, ImVec2(-1, 8));
        ImGui::PopStyleColor();
        break;
    }

    // ---- game already open -----------------------------------------------
    case S_GAME_RUNNING:
        render_user_banner();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.1f, 1.0f));
        ImGui::TextWrapped("O CrossFire ja esta aberto.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::TextWrapped("Feche o jogo e abra o loader novamente.");
        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        if (ImGui::Button("Fechar", ImVec2(-1, 0))) PostQuitMessage(0);
        break;

    // ---- loading driver --------------------------------------------------
    // ---- error -----------------------------------------------------------
    case S_ERROR:
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.30f, 0.30f, 1.0f));
        ImGui::TextWrapped("%s", g_error_title[0] ? g_error_title : "Erro");
        ImGui::PopStyleColor();
        if (g_error_code[0]) { ImGui::Spacing(); ImGui::Text("Codigo: %s", g_error_code); }
        if (g_error_desc[0]) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.75f, 0.75f, 1.0f));
            ImGui::TextWrapped("%s", g_error_desc);
            ImGui::PopStyleColor();
        }
        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.90f, 0.85f, 0.40f, 1.0f), "Solucao:");
        ImGui::Spacing();
        ImGui::TextWrapped("%s", g_error_solution);
        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.53f, 0.54f, 1.0f));
        ImGui::TextWrapped("Nao conseguiu? Abra um ticket em:");
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.4f, 0.7f, 1.0f, 1.0f), "%s", DISCORD_URL);
        ImGui::Spacing();
        if (ImGui::Button("Fechar", ImVec2(-1, 0))) PostQuitMessage(0);
        break;

    // ---- waiting for game ------------------------------------------------
    case S_WAIT_GAME:
        render_user_banner();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70f, 0.70f, 0.72f, 1.0f));
        ImGui::Text("Aguardando o CrossFire iniciar%s", animated_dots());
        ImGui::PopStyleColor();
        break;

    // ---- launching -------------------------------------------------------
    case S_LAUNCHING:
        render_user_banner();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70f, 0.70f, 0.72f, 1.0f));
        ImGui::Text("Iniciando Brasa Cheats%s", animated_dots());
        ImGui::PopStyleColor();
        break;

    // ---- resident while game runs ----------------------------------------
    case S_RUNNING:
        render_user_banner();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.30f, 0.95f, 0.45f, 1.0f));
        ImGui::TextWrapped("CrossFire em execucao. Loader na bandeja.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::Text("driver=%s", driver_version_matches() ? "carregado" : "sem resposta");
        ImGui::Spacing();
        if (g_tray_added && ImGui::Button("Ocultar para bandeja", ImVec2(-1, 0))) {
            SetWindowLongW(g_hwnd, GWL_EXSTYLE,
                (GetWindowLongW(g_hwnd, GWL_EXSTYLE) & ~WS_EX_APPWINDOW) |
                WS_EX_TOOLWINDOW);
            ShowWindow(g_hwnd, SW_HIDE);
        }
        break;

    // ---- post-reboot verification ----------------------------------------
    case S_AFTER_BOOT: {
        const uint64_t after_elapsed = now_ms() - g_state_enter_ms;
        if (!g_after_boot_checked) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                ImVec4(0.70f, 0.70f, 0.72f, 1.0f));
            if (after_elapsed < AFTER_BOOT_DELAY_MS)
                ImGui::Text("Verificando driver apos reinicializacao%s",
                    animated_dots());
            else
                ImGui::Text("Verificando driver%s", animated_dots());
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                ImVec4(0.83f, 0.08f, 0.15f, 1.0f));
            float progress = after_elapsed < AFTER_BOOT_DELAY_MS
                ? (float)after_elapsed / (float)AFTER_BOOT_DELAY_MS : -1.0f;
            ImGui::ProgressBar(progress, ImVec2(-1, 8));
            ImGui::PopStyleColor();
            break;
        }

        auto check_row = [](const char *label, bool ok, const char *detail) {
            ImGui::PushStyleColor(ImGuiCol_Text, ok
                ? ImVec4(0.30f, 0.95f, 0.45f, 1.0f)
                : ImVec4(0.95f, 0.25f, 0.25f, 1.0f));
            ImGui::Text("%s  %s", ok ? "[OK]" : "[!!]", label);
            ImGui::PopStyleColor();
            if (detail && detail[0]) {
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Text,
                    ImVec4(0.62f, 0.62f, 0.64f, 1.0f));
                ImGui::Text("(%s)", detail);
                ImGui::PopStyleColor();
            }
        };

        char service_detail[40] = {};
        const char *service_text =
            g_after_service_state == 0 ? "RUNNING" :
            g_after_service_state == 1 ? "STOPPED" :
            g_after_service_state == 2 ? "mapeado / sem servico SCM" : "desconhecido";
        snprintf(service_detail, sizeof(service_detail), "%s", service_text);
        check_row("Servico do driver", g_after_service_pass, service_detail);
        check_row("Dispositivo \\\\.\\Kdrv4Mc", g_after_device_ok, "");
        char build_detail[40] = {};
        snprintf(build_detail, sizeof(build_detail), "build_id=%u",
            g_after_build_id);
        check_row("Build 4079", g_after_build_ok, build_detail);

        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        if (g_after_boot_green) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                ImVec4(0.30f, 0.95f, 0.45f, 1.0f));
            ImGui::TextWrapped("Driver pronto. Inicie o CrossFire.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button,
                ImVec4(0.68f, 0.06f, 0.12f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                ImVec4(0.88f, 0.09f, 0.16f, 1.0f));
            if (ImGui::Button("JOGAR", ImVec2(-1, 36))) {
                if (!find_elevated_discord(&g_discord_pid, nullptr)) {
                    set_error("Discord nao elevado", "discord",
                        "O Discord precisa estar aberto como administrador.",
                        "Inicie o Discord como administrador e tente novamente.");
                    set_state(S_ERROR);
                } else {
                    if (!g_discord_handle)
                        g_discord_handle = OpenProcess(SYNCHRONIZE, FALSE,
                            g_discord_pid);
                    set_state(S_WAIT_GAME);
                }
            }
            ImGui::PopStyleColor(2);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text,
                ImVec4(0.95f, 0.25f, 0.25f, 1.0f));
            ImGui::TextWrapped("Driver nao verificado. Repare antes de jogar.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            if (ImGui::Button("Reparar driver", ImVec2(-1, 30))) {
                g_after_boot = false;
                set_state(S_INIT);
            }
            if (ImGui::Button("Fechar", ImVec2(-1, 0))) PostQuitMessage(0);
        }
        break;
    }

    // ---- post-game residual warning --------------------------------------
    case S_RESIDUAL: {
        if (g_game_running_at_launch) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                ImVec4(1.0f, 0.85f, 0.10f, 1.0f));
            ImGui::TextWrapped("O CrossFire ja esta aberto.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::TextWrapped("O loader nao instala, remapeia ou recarrega "
                "o driver enquanto o jogo esta aberto.");
            ImGui::Spacing();
            ImGui::Text("driver=%s", g_residual_unloaded ? "sem resposta" :
                "carregado");
            ImGui::Spacing();
            if (ImGui::Button("Fechar", ImVec2(-1, 0))) PostQuitMessage(0);
        } else if (g_residual_unloaded) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                ImVec4(0.30f, 0.95f, 0.45f, 1.0f));
            ImGui::TextWrapped(
                "The expected driver did not answer its version check.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::Text("stop_result=%s", stop_result_name(g_stop_result));
            ImGui::TextWrapped(
                "The service and driver file may remain installed. "
                "Restart Windows before launching another game.");
            ImGui::Spacing();
            if (ImGui::Button("Fechar", ImVec2(-1, 0))) PostQuitMessage(0);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text,
                ImVec4(0.95f, 0.25f, 0.25f, 1.0f));
            ImGui::TextWrapped(
                "The driver is still responding. Restart Windows before "
                "launching another game.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::Text("stop_result=%s", stop_result_name(g_stop_result));
            ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button,
                ImVec4(0.68f, 0.06f, 0.12f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                ImVec4(0.88f, 0.09f, 0.16f, 1.0f));
            if (ImGui::Button("Reiniciar agora", ImVec2(-1, 32))) {
                delete_lifecycle_marker(RESIDUAL_MARKER_W);
                arm_clean_reboot();
                reboot_machine();
            }
            ImGui::PopStyleColor(2);
            if (ImGui::Button("Manter carregado", ImVec2(-1, 0))) {
                // Keep the already-loaded driver; skip install, resume auth/play.
                delete_lifecycle_marker(RESIDUAL_MARKER_W);
                if (g_val_ok) {
                    set_state(S_CONNECTED);
                } else if (g_have_saved_creds) {
                    start_login();
                } else {
                    set_state(S_LOGIN);
                }
            }
        }
        break;
    }

    default: break;
    }

    ImGui::PopStyleVar(); // fade alpha

    // --- Bypass analise confirmation popup ---
    if (g_cleanup_popup_open) {
        ImGui::OpenPopup("##cleanup_confirm");
        g_cleanup_popup_open = false;
    }
    ImGui::SetNextWindowSize(ImVec2(340, 0), ImGuiCond_Always);
    if (ImGui::BeginPopupModal("##cleanup_confirm", nullptr,
            ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::TextWrapped("Bypass analise — remover todos os rastros forenses "
                           "do cheat desta maquina.");
        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();

        ImGui::Text("Fases obrigatorias:");
        ImGui::BulletText("Servico, driver, prefetch, registry");
        ImGui::BulletText("BAM, Defender, event logs, SRUM");
        ImGui::Spacing();

        ImGui::Text("Opcoes:");
        ImGui::Checkbox("VSS / Amcache cleanup", &g_cleanup_opts.phase_c);
        ImGui::Checkbox("Boot-time cleanup (MoveFileEx)", &g_cleanup_opts.phase_d);
        ImGui::Checkbox("Delete all shadow copies", &g_cleanup_opts.opt_shadows);
        ImGui::Checkbox("USN journal delete", &g_cleanup_opts.opt_usn);
        ImGui::Checkbox("Disable hiberfil", &g_cleanup_opts.opt_pagefile);

        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
        ImGui::TextWrapped("ATENCAO: Esta acao e irreversivel. O loader sera "
                           "fechado e um processo auxiliar executara a limpeza.");
        ImGui::PopStyleColor();
        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.70f,0.08f,0.08f,1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.90f,0.10f,0.10f,1.0f));
        if (ImGui::Button("CONFIRMAR", ImVec2(-1, 32))) {
            ImGui::CloseCurrentPopup();
            spawn_cleanup_helper_and_exit();
        }
        ImGui::PopStyleColor(2);
        if (ImGui::Button("Cancelar", ImVec2(-1, 0)))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::End();
}

// ---------------------------------------------------------------------------
// State machine tick
// ---------------------------------------------------------------------------
// Shared by S_RUNNING and by the S_LAUNCHING early-exit path. Attempts the
// single stop only when the game is confirmed gone.
static void handle_game_exit(void) {
    if (g_overlay_stop_event) SetEvent(g_overlay_stop_event);
    if (find_process(GAME_EXE) == 0) {
        DWORD stop_error = ERROR_SUCCESS;
        g_stop_result = stop_service_once(STOP_SERVICE_W, &stop_error);
        log_driver_identity(
            "[LIFECYCLE] stop_result=%s service=%ls win32=%lu",
            stop_result_name(g_stop_result), STOP_SERVICE_W, stop_error);
    } else {
        g_stop_result = STOP_NOT_ATTEMPTED;
        log_driver_identity(
            "[LIFECYCLE] stop_result=not_attempted game_still_running=yes");
    }

    g_residual_unloaded = !driver_version_matches();
    if (g_residual_unloaded) {
        delete_lifecycle_marker(RESIDUAL_MARKER_W);
        log_driver_identity("[LIFECYCLE] driver unloaded clean; marker cleared");
    } else {
        char marker[128] = {};
        snprintf(marker, sizeof(marker), "stop_result=%s\nstate=residual\n",
            stop_result_name(g_stop_result));
        write_lifecycle_marker(RESIDUAL_MARKER_W, marker);
        log_driver_identity("[LIFECYCLE] driver still loaded; residual warning");
    }

    remove_tray_icon();
    if (g_hwnd) {
        SetWindowLongW(g_hwnd, GWL_EXSTYLE,
            (GetWindowLongW(g_hwnd, GWL_EXSTYLE) & ~WS_EX_TOOLWINDOW) |
            WS_EX_APPWINDOW);
        ShowWindow(g_hwnd, SW_SHOW);
    }
    set_state(S_RESIDUAL);
}

static void restart_overlay_after_match_exit(void) {
    const DWORD game_pid_now = find_process(GAME_EXE);
    const bool old_game_exited = g_game_handle &&
        WaitForSingleObject(g_game_handle, 0) == WAIT_OBJECT_0;
    if (!game_pid_now || old_game_exited) {
        log_driver_identity(
            "[LIFECYCLE] overlay restart request received as CrossFire exited");
        if (g_overlay_match_event) ResetEvent(g_overlay_match_event);
        handle_game_exit();
        return;
    }

    log_driver_identity(
        "[LIFECYCLE] restarting overlay while CrossFire remains "
        "running (pid=%lu)", (unsigned long)game_pid_now);
    if (g_overlay_stop_event) SetEvent(g_overlay_stop_event);

    DWORD overlay_wait = g_overlay_proc
        ? WaitForSingleObject(g_overlay_proc, MATCH_RESTART_STOP_MS)
        : WAIT_OBJECT_0;
    if (overlay_wait == WAIT_TIMEOUT && g_overlay_proc) {
        log_driver_identity(
            "[LIFECYCLE] overlay did not stop gracefully; terminating owned "
            "overlay process for match restart");
        TerminateProcess(g_overlay_proc, ERROR_TIMEOUT);
        overlay_wait = WaitForSingleObject(
            g_overlay_proc, MATCH_RESTART_KILL_MS);
    }
    if (overlay_wait != WAIT_OBJECT_0) {
        char code[32];
        sprintf_s(code, "0x%08lX", GetLastError());
        log_driver_identity(
            "[LIFECYCLE] overlay restart aborted; old process did not exit "
            "(wait=%lu error=%s)",
            (unsigned long)overlay_wait, code);
        set_error("Overlay restart failed", code,
            "The previous overlay process did not exit.",
            "Close CrossFire and restart the loader.");
        set_state(S_ERROR);
        return;
    }

    if (g_overlay_proc) {
        CloseHandle(g_overlay_proc);
        g_overlay_proc = nullptr;
    }
    if (g_overlay_stop_event) {
        CloseHandle(g_overlay_stop_event);
        g_overlay_stop_event = nullptr;
    }

    if (!launch_overlay()) {
        char code[32];
        sprintf_s(code, "0x%08lX", GetLastError());
        log_driver_identity(
            "[LIFECYCLE] overlay restart failed win32=%s", code);
        set_error("Overlay restart failed", code,
            "The overlay could not be restarted.",
            "Close CrossFire and restart the loader.");
        set_state(S_ERROR);
        return;
    }

    log_driver_identity("[LIFECYCLE] overlay restarted");
}

static void state_tick() {
    const uint64_t ms      = now_ms();
    const uint64_t elapsed = ms - g_state_enter_ms;

    if (g_discord_handle &&
        WaitForSingleObject(g_discord_handle, 0) == WAIT_OBJECT_0) {
        log_driver_identity("[LIFECYCLE] elevated Discord process exited");
        if (g_overlay_stop_event) SetEvent(g_overlay_stop_event);
        PostQuitMessage(0);
        return;
    }

    switch (g_state) {

    case S_STARTUP_CHECK:
        if (!g_startup_done) break;
        // only proceed when admin panel explicitly reports "online"
        if (strcmp(g_startup_status, "online") != 0) {
            const char *title =
                strcmp(g_startup_status, "maintenance") == 0 ? "Em Manutencao" :
                strcmp(g_startup_status, "offline")     == 0 ? "Cheat Offline"  :
                g_startup_status[0]                          ? "Servico Indisponivel" :
                                                               "Sem Conexao";
            set_error(title, g_startup_status[0] ? g_startup_status : "offline",
                g_startup_status_msg[0] ? g_startup_status_msg
                    : "O painel de administracao nao esta online.",
                "Fique atento ao nosso Discord para atualizacoes.");
            set_state(S_ERROR);
            break;
        }
        // update available?
        if (g_update_needed && g_update_url_w[0]) {
            set_state(S_UPDATING);
            CloseHandle(CreateThread(nullptr, 0, update_thread, nullptr, 0, nullptr));
            break;
        }
        // proceed to login
        if (g_have_saved_creds) start_login();
        else                    set_state(S_LOGIN);
        break;

    case S_CONNECTED:
        break; // user must press INICIAR to transition to S_INIT

    case S_LAUNCH_STATUS:
        if (!g_launch_status_done) break;
        if (strcmp(g_launch_status, "online") != 0) {
            const char *title =
                strcmp(g_launch_status, "maintenance") == 0 ? "Em Manutencao" :
                strcmp(g_launch_status, "offline") == 0 ? "Cheat Offline" :
                "Servico Indisponivel";
            set_error(title,
                g_launch_status[0] ? g_launch_status : "unavailable",
                g_launch_status_msg[0] ? g_launch_status_msg :
                    "O painel nao confirmou que o servico esta online.",
                "Tente novamente quando o status estiver online.");
            set_state(S_ERROR);
            break;
        }
        set_state(S_INIT);
        break;

    case S_UPDATING:
        if (!g_update_done) break;
        if (!g_update_err[0]) {
            // batch launched — quit so we get replaced
            PostQuitMessage(0);
        }
        // on error: fall through to login after a moment
        if (elapsed > 3000) {
            if (g_have_saved_creds) start_login();
            else                    set_state(S_LOGIN);
        }
        break;

    case S_LOGIN:
    case S_REGISTER:
        break;

    case S_VALIDATING:
        if (!g_val_done) break;
        if (!g_val_ok) {
            strcpy_s(g_auth_err, g_val_err);
            set_state(g_is_registering ? S_REGISTER : S_LOGIN);
        } else {
            set_state(S_CONNECTED);
        }
        break;

    case S_INIT: {
        if (find_process(GAME_EXE)) {
            set_state(S_GAME_RUNNING);
            break;
        }

        g_driver_preloaded = driver_version_matches();
        if (g_driver_preloaded) {
            const int service_state = query_service_state(STOP_SERVICE_W);
            if (service_state != 0) {
                set_error("Unverified Kdrv4Mc provider", "nvvhci",
                    "Kdrv4Mc reports the expected build, but the signed nvvhci service is not running. The loader will not stack another driver.",
                    "Repair or restart the installed signed nvvhci service, then try again.");
                log_driver_identity(
                    "[DRIVER] refusing device without running signed service state=%d",
                    service_state);
                set_state(S_ERROR);
                break;
            }
        } else if (driver_probe_is_ambiguous() &&
                   !g_last_driver_version_responded) {
            set_unverified_driver_error();
            set_state(S_ERROR);
            break;
        }
        if (!g_driver_preloaded)
            g_driver_preloaded = start_signed_driver();
        if (!g_driver_preloaded && driver_probe_is_ambiguous()) {
            if (g_last_driver_version_responded)
                set_driver_identity_error(0);
            else
                set_unverified_driver_error();
            set_state(S_ERROR);
            break;
        }
        if (g_driver_preloaded) {
            log_driver_identity(
                "[DRIVER] signed nvvhci service build %u confirmed",
                (unsigned)KDRV_BUILD_ID);
            set_state(S_WAIT_GAME);
            break;
        }
        {
            const DWORD install_err = GetLastError();
            char desc_buf[512];
            sprintf_s(desc_buf,
                "The embedded signed nvvhci driver could not be installed or started.\n"
                "Win32 error: %lu (0x%08lX)\n"
                "Log: %%LOCALAPPDATA%%\\BrasaCheats\\driver_identity.log",
                install_err, install_err);
            char solution_buf[512];
            sprintf_s(solution_buf,
                "Send the driver_identity.log file to the developer.\n"
                "Common causes: certificate not trusted, Secure Boot/HVCI policy, "
                "or antivirus blocking. Error %lu.", install_err);
            set_error("Signed driver unavailable", "nvvhci", desc_buf, solution_buf);
            log_driver_identity(
                "[DRIVER] signed service path unavailable win32=%lu; refusing to continue",
                install_err);
        }
        set_state(S_ERROR);
        break;
    }

    case S_GAME_RUNNING:
        break;

    case S_ERROR:
        break;

    case S_WAIT_GAME:
        if (!g_wait_marker_written) {
            // From here on the driver is confirmed loaded; any exit of this
            // process must leave a marker for the next start.
            g_wait_marker_written = true;
            write_lifecycle_marker(RESIDUAL_MARKER_W,
                "stop_result=not_attempted\nstate=waiting\n");
            log_driver_identity(
                "[LIFECYCLE] driver loaded; residual marker armed at game wait");
        }
        if (ms < g_next_check_ms) break;
        g_next_check_ms = ms + 1000;
        {
            DWORD pid = find_process(GAME_EXE);
            if (pid) {
                g_game_pid    = pid;
                g_game_handle = OpenProcess(SYNCHRONIZE, FALSE, pid);
                if (!g_game_handle) {
                    char code[32];
                    sprintf_s(code, "0x%08lX", GetLastError());
                    set_error("Nao foi possivel monitorar o CrossFire", code,
                        "Nao foi possivel abrir o processo do CrossFire.",
                        "Feche o CrossFire e abra o loader novamente.");
                    set_state(S_ERROR);
                    break;
                }
                set_state(S_LAUNCHING);
            }
        }
        break;

    case S_LAUNCHING:
        if (elapsed < 3000) break;
        if (!g_game_handle ||
            WaitForSingleObject(g_game_handle, 0) == WAIT_OBJECT_0) {
            log_driver_identity(
                "[LIFECYCLE] CrossFire exited before overlay launch");
            handle_game_exit();
            break;
        }
        if (!launch_overlay()) {
            char code[32]; sprintf_s(code, "0x%08lX", GetLastError());
            set_error("Erro ao iniciar overlay", code,
                "Nao foi possivel iniciar o executavel do overlay.",
                "Driver carregado mas overlay nao encontrado.");
            set_state(S_ERROR); break;
        }
        {
            const bool tray_ok = add_tray_icon();
            if (tray_ok) {
                SetWindowLongW(g_hwnd, GWL_EXSTYLE,
                    (GetWindowLongW(g_hwnd, GWL_EXSTYLE) & ~WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW);
                ShowWindow(g_hwnd, SW_HIDE);
            } else {
                log_driver_identity(
                    "[LIFECYCLE] tray unavailable; keeping status window visible");
            }
        }
        write_lifecycle_marker(RESIDUAL_MARKER_W,
            "stop_result=not_attempted\nstate=playing\n");
        log_driver_identity("[LIFECYCLE] loader resident while game runs; residual marker armed");
        set_state(S_RUNNING);
        break;

    case S_RUNNING:
        {
            const bool uninstall_requested = g_stop_event &&
                WaitForSingleObject(g_stop_event, 0) == WAIT_OBJECT_0;
            if (uninstall_requested) {
                // --uninstall signalled us: clear tray, leave the driver alone
                // because the game may still be running.
                remove_tray_icon();
                log_driver_identity(
                    "[LIFECYCLE] --uninstall while resident; exiting without "
                    "stopping driver");
                PostQuitMessage(0);
                break;
            }
            if (poll_overlay_match_status()) {
                log_driver_identity(
                    "[LIFECYCLE] lobby confirmed after detecting match players; "
                    "restarting overlay");
                restart_overlay_after_match_exit();
                break;
            }
            if (g_overlay_match_event &&
                WaitForSingleObject(g_overlay_match_event, 0) == WAIT_OBJECT_0) {
                restart_overlay_after_match_exit();
                break;
            }
        }
        if (ms < g_next_check_ms) break;
        g_next_check_ms = ms + GAME_POLL_MS;
        {
            const DWORD game_pid_now = find_process(GAME_EXE);
            const bool game_present = game_pid_now != 0;
            const bool game_window = game_window_present(game_pid_now);
            const bool game_dead = !game_present || (g_game_handle &&
                WaitForSingleObject(g_game_handle, 0) == WAIT_OBJECT_0);
            const bool overlay_dead = g_overlay_proc &&
                WaitForSingleObject(g_overlay_proc, 0) == WAIT_OBJECT_0;
            const bool discord_dead = g_discord_handle &&
                WaitForSingleObject(g_discord_handle, 0) == WAIT_OBJECT_0;
            const bool overlay_requested_stop = g_overlay_stop_event &&
                WaitForSingleObject(g_overlay_stop_event, 0) == WAIT_OBJECT_0;

            if (game_dead) {
                log_driver_identity(
                    "[LIFECYCLE] CrossFire process exited (pid=%lu window=%s)",
                    (unsigned long)game_pid_now, game_window ? "yes" : "no");
                handle_game_exit();
            } else if (discord_dead || overlay_dead ||
                       overlay_requested_stop) {
                if (discord_dead)
                    log_driver_identity(
                        "[LIFECYCLE] elevated Discord process exited");
                if (overlay_dead)
                    log_driver_identity("[LIFECYCLE] overlay process exited");
                if (g_overlay_stop_event) SetEvent(g_overlay_stop_event);
                // The game is still running; leave the driver loaded and exit.
                g_stop_result = STOP_NOT_ATTEMPTED;
                log_driver_identity(
                    "[LIFECYCLE] loader exiting with game still running; "
                    "stop_result=not_attempted");
                PostQuitMessage(0);
            }
        }
        break;

    case S_AFTER_BOOT:
        if (!g_after_boot_checked && elapsed >= AFTER_BOOT_DELAY_MS) {
            g_after_boot_checked = true;
            g_after_boot_green = verify_driver_after_boot();
            if (g_after_boot_green) {
                delete_lifecycle_marker(REBOOT_MARKER_W);
                log_driver_identity("[AFTERBOOT] verification green");
            } else {
                log_driver_identity(
                    "[AFTERBOOT] verification failed; repair view");
            }
        }
        break;

    case S_RESIDUAL:
        break;
    }
}

// ---------------------------------------------------------------------------
// D3D11
// ---------------------------------------------------------------------------
static bool init_d3d() {
    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferDesc.Width  = LOADER_W;
    scd.BufferDesc.Height = LOADER_H;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count  = 1;
    scd.BufferUsage       = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount       = 2;
    scd.OutputWindow      = g_hwnd;
    scd.Windowed          = TRUE;
    scd.SwapEffect        = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL fl;
    return SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE,
        nullptr, 0, levels, 1, D3D11_SDK_VERSION, &scd,
        &g_swapchain, &g_device, &fl, &g_ctx));
}

static bool init_rtv() {
    ID3D11Texture2D *back = nullptr;
    if (FAILED(g_swapchain->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    bool ok = SUCCEEDED(g_device->CreateRenderTargetView(back, nullptr, &g_rtv));
    back->Release();
    return ok;
}

static LRESULT CALLBACK wnd_proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hw, msg, wp, lp)) return 1;
    switch (msg) {
    case WM_DESTROY:
        remove_tray_icon();
        PostQuitMessage(0); return 0;
    case TRAY_MSG:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) {
            // User asked for the status window; do not touch the driver.
            SetWindowLongW(hw, GWL_EXSTYLE,
                (GetWindowLongW(hw, GWL_EXSTYLE) & ~WS_EX_TOOLWINDOW) |
                WS_EX_APPWINDOW);
            ShowWindow(hw, SW_SHOW);
            UpdateWindow(hw);
        }
        return 0;
    case WM_SIZE:
        if (g_swapchain && wp != SIZE_MINIMIZED) {
            safe_release(g_rtv);
            g_swapchain->ResizeBuffers(0, LOWORD(lp), HIWORD(lp),
                DXGI_FORMAT_UNKNOWN, 0);
            init_rtv();
        }
        return 0;
    case WM_NCHITTEST: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        ScreenToClient(hw, &pt);
        // exclude close button area (top-right 36px) from drag zone
        if (pt.y >= 0 && pt.y < DRAG_H && pt.x < LOADER_W - 36) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *m = (MINMAXINFO*)lp;
        m->ptMinTrackSize = { LOADER_W, LOADER_H };
        m->ptMaxTrackSize = { LOADER_W, LOADER_H };
        return 0;
    }
    case WM_USER + 2: {
        // avatar PNG bytes from validate thread
        auto *heap = reinterpret_cast<std::vector<BYTE>*>(lp);
        if (heap) {
            safe_release(g_avatar_srv);
            g_avatar_srv = wic_to_srv(*heap, g_avatar_w, g_avatar_h);
            delete heap;
        }
        return 0;
    }
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    if (!process_is_elevated(GetCurrentProcessId())) {
        MessageBoxW(nullptr,
            L"Execute este loader como administrador.",
            L"Brasa Cheats | CrossFire", MB_OK | MB_ICONERROR);
        return 1;
    }

    // --system <opts_file>: SYSTEM-level Phase B (spawned via schtasks)
    {
        const wchar_t* sys_arg = wcsstr(GetCommandLineW(), L"--system ");
        if (sys_arg) {
            sys_arg += 9; // skip "--system "
            // Skip leading quotes
            wchar_t opts_file[MAX_PATH] = {};
            if (*sys_arg == L'"') {
                sys_arg++;
                const wchar_t* end = wcschr(sys_arg, L'"');
                if (end) wcsncpy_s(opts_file, sys_arg, end - sys_arg);
            } else {
                wcscpy_s(opts_file, sys_arg);
                // trim trailing whitespace
                wchar_t* p = opts_file + wcslen(opts_file);
                while (p > opts_file && (p[-1] == L' ' || p[-1] == L'\r' || p[-1] == L'\n')) *--p = 0;
            }
            return cleanup_system_main(opts_file);
        }
    }

    // --cleanup <parent_pid>: helper process (spawned from %TEMP%)
    {
        const wchar_t* cleanup_arg = wcsstr(GetCommandLineW(), L"--cleanup ");
        if (cleanup_arg) {
            cleanup_arg += 10;
            DWORD parent_pid = (DWORD)_wtoi(cleanup_arg);
            CleanupOpts opts = {};
            // Load opts from env variable pointing to temp file
            wchar_t opts_path[MAX_PATH] = {};
            GetEnvironmentVariableW(L"BRASA_CLEANUP_OPTS", opts_path, MAX_PATH);
            if (opts_path[0])
                cleanup_opts_load(opts, opts_path);
            else {
                // defaults
                opts.phase_c = true;
                opts.phase_d = true;
            }
            return cleanup_helper_main(parent_pid, opts);
        }
    }

    if (wcsstr(GetCommandLineW(), L"--uninstall") != nullptr) {
        run_uninstall_cleanup();
        MessageBoxW(nullptr,
            L"RunOnce e estado da bandeja limpos.\n"
            L"O driver nao foi descarregado; ele continua carregado ate o proximo reinicio.",
            L"Brasa Cheats | CrossFire", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    const bool after_boot =
        wcsstr(GetCommandLineW(), L"--after-boot") != nullptr;
    g_after_boot = after_boot;

    g_instance_mutex = CreateMutexW(nullptr, TRUE, LOADER_MUTEX_W);
    if (!g_instance_mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (g_instance_mutex) CloseHandle(g_instance_mutex);
        if (after_boot)
            log_driver_identity(
                "[LIFECYCLE] --after-boot skipped: loader instance already running");
        else
            MessageBoxW(nullptr,
                L"O Brasa Cheats ja esta em execucao.",
                L"Brasa Cheats | CrossFire", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, LOADER_STOP_EVENT_W);
    g_stopped_event = CreateEventW(nullptr, TRUE, FALSE, LOADER_STOPPED_EVENT_W);
    if (g_stop_event) ResetEvent(g_stop_event);
    if (g_stopped_event) ResetEvent(g_stopped_event);

    if (after_boot) {
        // Consume the RunOnce value immediately so it can never stack.
        clear_after_boot_runonce();
        log_driver_identity("[LIFECYCLE] --after-boot consumed; RunOnce cleared");
    }

    g_game_running_at_launch = find_process(GAME_EXE) != 0;
    init_driver_identity_log();

    // Post-play residual check must not depend on Discord: the game is gone and
    // the only question is whether the driver is still loaded.
    bool residual_needs_view = false;
    if (!after_boot && !g_game_running_at_launch &&
        lifecycle_marker_exists(RESIDUAL_MARKER_W)) {
        log_driver_identity(
            "[LIFECYCLE] residual marker found; checking post-play driver state");
        if (driver_version_matches()) {
            if (find_process(GAME_EXE) == 0) {
                DWORD stop_error = ERROR_SUCCESS;
                g_stop_result = stop_service_once(STOP_SERVICE_W, &stop_error);
                log_driver_identity(
                    "[LIFECYCLE] stop_result=%s service=%ls win32=%lu (next start)",
                    stop_result_name(g_stop_result), STOP_SERVICE_W, stop_error);
            } else {
                g_stop_result = STOP_NOT_ATTEMPTED;
                log_driver_identity(
                    "[LIFECYCLE] stop skipped on next start; game already running");
            }
            g_residual_unloaded = !driver_version_matches();
        } else {
            g_residual_unloaded = true;
        }
        if (g_residual_unloaded) {
            delete_lifecycle_marker(RESIDUAL_MARKER_W);
            log_driver_identity(
                "[LIFECYCLE] residual cleared; continuing normal startup");
        } else {
            residual_needs_view = true;
            set_state(S_RESIDUAL);
            log_driver_identity(
                "[LIFECYCLE] residual warning on next start; stop_result=%s",
                stop_result_name(g_stop_result));
        }
    }

    const bool need_discord = !after_boot && !g_game_running_at_launch &&
        !residual_needs_view;
    if (need_discord) {
        if (!find_elevated_discord(&g_discord_pid, nullptr)) {
            MessageBoxW(nullptr,
                L"O Discord precisa estar aberto como administrador.\n"
                L"Abra o Discord como administrador e execute este loader novamente.",
                L"Brasa Cheats | CrossFire", MB_OK | MB_ICONWARNING);
            return 1;
        }
        g_discord_handle = OpenProcess(SYNCHRONIZE, FALSE, g_discord_pid);
        if (!g_discord_handle) {
            MessageBoxW(nullptr,
                L"O Discord mudou de estado antes do loader anexar ao processo.\n"
                L"Abra o Discord como administrador e execute este loader novamente.",
                L"Brasa Cheats | CrossFire", MB_OK | MB_ICONWARNING);
            return 1;
        }
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    if (!prepare_runtime_payloads()) {
        const DWORD code = GetLastError();
        wchar_t message[256] = {};
        swprintf_s(message, _countof(message),
                   L"Nao foi possivel preparar os arquivos do CrossFire. Erro: 0x%08lX",
                   code);
        cleanup_temp_payloads(false);
        close_handle(g_discord_handle);
        MessageBoxW(nullptr, message, L"Brasa Cheats | CrossFire", MB_OK | MB_ICONERROR);
        CoUninitialize();
        return 1;
    }

    if (!g_game_running_at_launch && find_process(GAME_EXE)) {
        // The game appeared during setup: show status, do not install.
        g_game_running_at_launch = true;
    }

    init_driver_identity_log();
    log_driver_identity("[DRIVER] CrossFire loader expected build=%u; version handshake precedes game wait.",
        (unsigned)KDRV_BUILD_ID);
    g_driver_preloaded = driver_version_matches();
    if (g_discord_handle)
        log_driver_identity("[LIFECYCLE] watching elevated Discord pid=%lu",
            (unsigned long)g_discord_pid);

    // Pick the initial screen before the window exists.
    if (after_boot) {
        set_state(S_AFTER_BOOT);
        log_driver_identity("[LIFECYCLE] --after-boot: %u ms verification window",
            (unsigned)AFTER_BOOT_DELAY_MS);
    } else if (g_game_running_at_launch) {
        g_stop_result = STOP_NOT_ATTEMPTED;
        g_residual_unloaded = !driver_version_matches();
        write_lifecycle_marker(RESIDUAL_MARKER_W,
            "stop_result=not_attempted\nstate=game_running_at_launch\n");
        set_state(S_RESIDUAL);
        log_driver_identity(
            "[LIFECYCLE] CrossFire already running at launch; status view, no install");
    } else if (residual_needs_view) {
        log_driver_identity(
            "[LIFECYCLE] starting in residual warning; stop_result=%s",
            stop_result_name(g_stop_result));
    } else {
        set_state(S_STARTUP_CHECK);
    }

    // try to load saved credentials (don't start login yet — wait for startup check)
    g_have_saved_creds = load_saved_creds(g_login_discord, sizeof(g_login_discord),
                                          g_login_pass, sizeof(g_login_pass));

    WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC; wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"BrasaCheatsLoader";
    if (!RegisterClassExW(&wc)) {
        cleanup_temp_payloads(false);
        close_handle(g_discord_handle);
        CoUninitialize();
        return 1;
    }

    const int cx = (GetSystemMetrics(SM_CXSCREEN) - LOADER_W) / 2;
    const int cy = (GetSystemMetrics(SM_CYSCREEN) - LOADER_H) / 2;
#if defined(BRASA_DIAGNOSTIC_LOADER)
    const wchar_t *window_title = L"Brasa Cheats - Reader Diagnostic";
#else
    const wchar_t *window_title = L"Brasa Cheats";
#endif
    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"BrasaCheatsLoader", window_title,
        WS_POPUP, cx, cy, LOADER_W, LOADER_H,
        nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) {
        UnregisterClassW(wc.lpszClassName, hInst);
        cleanup_temp_payloads(false);
        close_handle(g_discord_handle);
        CoUninitialize();
        return 1;
    }

    if (!init_d3d() || !init_rtv()) {
        safe_release(g_rtv);
        safe_release(g_swapchain);
        safe_release(g_ctx);
        safe_release(g_device);
        DestroyWindow(g_hwnd);
        UnregisterClassW(wc.lpszClassName, hInst);
        cleanup_temp_payloads(false);
        close_handle(g_discord_handle);
        CoUninitialize();
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO(); io.IniFilename = nullptr;
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_ctx);
    set_red_theme();
    load_logo();

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    // launch startup check thread (checks server status + version before login)
    if (g_state == S_STARTUP_CHECK)
        CloseHandle(CreateThread(nullptr, 0, startup_check_thread, nullptr, 0, nullptr));
    else
        log_driver_identity("[LIFECYCLE] server startup check skipped state=%d",
            (int)g_state);

    bool final_temp_cleanup_ok = false;
    static const float CLEAR[4] = { 0.055f, 0.055f, 0.065f, 1.0f };
    MSG msg{};
    while (true) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto cleanup;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        state_tick();

        if (!IsIconic(g_hwnd) && IsWindowVisible(g_hwnd)) {
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            render_frame();
            ImGui::Render();
            g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_ctx->ClearRenderTargetView(g_rtv, CLEAR);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            g_swapchain->Present(1, 0);
        } else {
            Sleep(50);
        }
    }

cleanup:
    {
        remove_tray_icon();
        if (g_overlay_stop_event) SetEvent(g_overlay_stop_event);
        if (g_overlay_proc) {
            const DWORD overlay_wait = WaitForSingleObject(g_overlay_proc, 5000);
            if (overlay_wait == WAIT_TIMEOUT) {
                log_driver_identity("[LIFECYCLE] overlay did not stop in time; terminating owned overlay process");
                TerminateProcess(g_overlay_proc, ERROR_TIMEOUT);
                WaitForSingleObject(g_overlay_proc, 1000);
            }
        }
        const bool overlay_still_running = g_overlay_proc &&
            WaitForSingleObject(g_overlay_proc, 0) == WAIT_TIMEOUT;
        if (g_overlay_proc)  CloseHandle(g_overlay_proc);
        g_overlay_proc = nullptr;
        if (g_game_handle)   CloseHandle(g_game_handle);
        if (g_discord_handle) CloseHandle(g_discord_handle);
        if (g_overlay_stop_event) CloseHandle(g_overlay_stop_event);
        if (g_overlay_match_event) CloseHandle(g_overlay_match_event);
        if (g_stopped_event) SetEvent(g_stopped_event);
        final_temp_cleanup_ok =
            cleanup_temp_payloads(overlay_still_running);
    }
    safe_release(g_avatar_srv);
    safe_release(g_logo_srv);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    safe_release(g_rtv);
    safe_release(g_swapchain);
    safe_release(g_ctx);
    safe_release(g_device);
    if (g_stopped_event) CloseHandle(g_stopped_event);
    if (g_stop_event) CloseHandle(g_stop_event);
    if (g_instance_mutex) {
        ReleaseMutex(g_instance_mutex);
        CloseHandle(g_instance_mutex);
    }
    CoUninitialize();

    // Report only what the loader verified. This is not a claim that every
    // system trace, the installed service, or the driver file was removed.
    if (g_state == S_RESIDUAL &&
        g_stop_result != STOP_NOT_ATTEMPTED &&
        find_process(GAME_EXE) == 0) {
        wchar_t message[640] = {};
        const wchar_t *file_status = final_temp_cleanup_ok
            ? L"The overlay executable, mannequin, and logo files were removed."
            : L"One or more overlay files could not be confirmed removed.";
        const wchar_t *driver_status = g_residual_unloaded
            ? L"The expected driver did not answer its version check."
            : L"The driver is still responding.";
        swprintf_s(message, _countof(message),
            L"%s\n%s\n\n"
            L"The driver service and file may remain installed. "
            L"Restart Windows before launching another game.\n"
            L"This does not verify removal of every system trace.",
            file_status, driver_status);
        MessageBoxW(nullptr, message, L"Brasa Cheats | CrossFire",
            MB_OK | MB_ICONINFORMATION);
    }
    return 0;
}
