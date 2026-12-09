// CrossFire external overlay entry point.
// CrossFire overlay requires the Discord surface and fails closed otherwise.
// INSERT = menu, END = close the overlay (the driver stays loaded).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <string.h>
#include <wchar.h>

#include "drv.h"
#include "game.h"
#include "skeleton.h"
#include "reader.h"
#include "esp.h"
#include "aim.h"
#include "visapc.h"
#include "menu.h"
#include "features.h"
#include "vischeck.h"
#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "overlay/IOverlaySurface.hpp"
#include "overlay/InputCapture.hpp"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

IOverlaySurface* make_own_window_surface();
void             own_window_resize(IOverlaySurface*, UINT w, UINT h);
bool             own_window_set_capture_excluded(IOverlaySurface*, bool);
IOverlaySurface* make_discord_overlay_surface();
bool             discord_process_running();
bool             discord_overlay_available(HWND gameHwnd);
static bool      g_is_own_surface = false;
static char      g_surface_label[32] = "none";
static bool      g_hide_watermark = false;
static bool      g_stream_mode = false;
static bool      g_surface_stream_mode = false;
static bool      g_stream_anchor_visible = true;
static ULONGLONG g_last_anchor_check = 0;

// ------------------------------------------------------------------- globals
static HANDLE g_mutex  = nullptr;
static HANDLE g_worker = nullptr;
static HANDLE g_lifecycle_worker = nullptr;
static HANDLE g_shutdown_event = nullptr;
static HANDLE g_game_watch = nullptr;
static HANDLE g_match_end_event = nullptr;
static volatile LONG g_stop = 0;
static volatile LONG g_shutdown_reason = 0;
static DWORD g_expected_game_pid = 0;
static DWORD g_ui_thread_id = 0;
static constexpr ULONGLONG kMatchExitDebounceMs = 1200;

enum ShutdownReason {
    SHUTDOWN_NONE = 0,
    SHUTDOWN_GAME_EXITED = 1,
    SHUTDOWN_DISCORD_EXITED = 2,
    SHUTDOWN_MONITOR_FAILED = 3,
    SHUTDOWN_LOADER_REQUESTED = 4,
};

static SRWLOCK g_lock      = SRWLOCK_INIT;
static SRWLOCK g_view_lock = SRWLOCK_INIT;

struct View { float x = 0, y = 0, w = 0, h = 0; };
static View g_view;

static GameData     g_frame;
static EspConfig    g_esp;
static AimCfg       g_aim;
static AimResult    g_ar;

static bool  g_menu_open  = false;
static bool  g_focus_next = false;
static float g_fps        = 0.0f;
static FILE* g_log        = nullptr;

static Features g_features{};
static SRWLOCK  g_feat_lock = SRWLOCK_INIT;

struct DebugCounters {
    ULONGLONG send_input_per_s;
    ULONGLONG ioctl_per_s;
    ULONGLONG read_ioctl_per_s;
    ULONGLONG read_bytes_per_s;
    DWORD     foreground_pid;
    ULONGLONG foreground_hwnd;
    char      foreground_title[128];
    int       bone_valid[CF_MAX_PLAYERS];
    int       health_disp[CF_MAX_PLAYERS];
    int       bone_count_total;
    AimDiag   aim;
};
static DebugCounters g_dbg{};
static volatile DWORD g_connected_pid = 0;

static IOverlaySurface* g_surface = nullptr;
struct MenuScreenRect { LONG left = 0, top = 0, right = 0, bottom = 0; };
static MenuScreenRect g_menu_screen_rect{};
static bool g_menu_screen_rect_valid = false;

// Virtual desktop dimensions and game window HWND (vp offset only).
static int  g_desktop_x = 0, g_desktop_y = 0;
static int  g_desktop_w = 1920, g_desktop_h = 1080;
static HWND g_game_hwnd = nullptr;

static void logf(const char* fmt, ...)
{
    if (!g_log) {
        // Truncate once per run, then append.  The Discord surface logs through
        // an independent appender, so appending at EOF keeps both intact.
        DeleteFileA("audiosvc_diag.log");
        g_log = fopen("audiosvc_diag.log", "ab");
    }
    if (!g_log) return;
    fseek(g_log, 0, SEEK_END);
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_log, "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
    fputc('\n', g_log); fflush(g_log);
}

static DWORD WINAPI lifecycle_worker(LPVOID)
{
    for (;;) {
        const DWORD stop = WaitForSingleObject(g_shutdown_event, 100);
        if (stop == WAIT_OBJECT_0) {
            if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) return 0;
            InterlockedExchange(
                &g_shutdown_reason, SHUTDOWN_LOADER_REQUESTED);
            break;
        }
        if (stop == WAIT_FAILED) {
            InterlockedExchange(&g_shutdown_reason, SHUTDOWN_MONITOR_FAILED);
            break;
        }

        const DWORD game_state = g_game_watch
            ? WaitForSingleObject(g_game_watch, 0) : WAIT_FAILED;
        if (game_state == WAIT_OBJECT_0) {
            InterlockedExchange(&g_shutdown_reason, SHUTDOWN_GAME_EXITED);
            break;
        }
        if (game_state == WAIT_FAILED) {
            InterlockedExchange(&g_shutdown_reason, SHUTDOWN_MONITOR_FAILED);
            break;
        }
        if (!discord_process_running()) {
            InterlockedExchange(&g_shutdown_reason, SHUTDOWN_DISCORD_EXITED);
            break;
        }
    }

    InterlockedExchange(&g_stop, 1);
    const LONG reason = InterlockedCompareExchange(&g_shutdown_reason, 0, 0);
    logf("lifecycle shutdown reason=%s",
         reason == SHUTDOWN_GAME_EXITED ? "CrossFire closed" :
         reason == SHUTDOWN_DISCORD_EXITED ? "Discord closed" :
         reason == SHUTDOWN_LOADER_REQUESTED ? "loader requested shutdown" :
         "monitor failed");
    if (g_ui_thread_id)
        PostThreadMessageW(g_ui_thread_id, WM_QUIT, 0, 0);
    return 0;
}

static void apply_clickthrough()
{
    if (g_surface) g_surface->setMenuOpen(g_menu_open);
}

static bool update_menu_screen_rect()
{
    g_menu_screen_rect_valid = false;
    if (!g_menu_open) {
        menu_clear_hit_bounds();
        return false;
    }

    float x = 0, y = 0, w = 0, h = 0;
    if (!menu_get_hit_bounds(&x, &y, &w, &h) || w <= 0 || h <= 0)
        return false;

    POINT origin{ g_desktop_x, g_desktop_y };
    if (!g_is_own_surface) {
        if (!g_game_hwnd || !IsWindow(g_game_hwnd)) return false;
        origin = POINT{ 0, 0 };
        if (!ClientToScreen(g_game_hwnd, &origin)) return false;
    }

    g_menu_screen_rect.left = origin.x + (LONG)x;
    g_menu_screen_rect.top = origin.y + (LONG)y;
    g_menu_screen_rect.right = origin.x + (LONG)(x + w);
    g_menu_screen_rect.bottom = origin.y + (LONG)(y + h);
    g_menu_screen_rect_valid = true;
    return true;
}

static bool cursor_inside_menu()
{
    if (!g_menu_screen_rect_valid) return false;
    POINT p{};
    if (!GetCursorPos(&p)) return false;
    return p.x >= g_menu_screen_rect.left && p.x < g_menu_screen_rect.right &&
           p.y >= g_menu_screen_rect.top && p.y < g_menu_screen_rect.bottom;
}

struct OwnedWindowAudit {
    DWORD pid = 0;
    unsigned visible = 0;
    unsigned topmost = 0;
    HWND first_visible = nullptr;
    HWND first_topmost = nullptr;
};

static BOOL CALLBACK audit_owned_window_cb(HWND hwnd, LPARAM param)
{
    auto* audit = reinterpret_cast<OwnedWindowAudit*>(param);
    DWORD owner = 0;
    GetWindowThreadProcessId(hwnd, &owner);
    if (owner != audit->pid) return TRUE;
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOPMOST) {
        ++audit->topmost;
        if (!audit->first_topmost) audit->first_topmost = hwnd;
    }
    if (IsWindowVisible(hwnd)) {
        ++audit->visible;
        if (!audit->first_visible) audit->first_visible = hwnd;
    }
    return TRUE;
}

static bool audit_owned_windows(const char* phase)
{
    OwnedWindowAudit audit{};
    audit.pid = GetCurrentProcessId();
    EnumWindows(audit_owned_window_cb, reinterpret_cast<LPARAM>(&audit));
    logf("window audit phase=%s pid=%lu visible_top_level=%u topmost_top_level=%u",
         phase, (unsigned long)audit.pid, audit.visible, audit.topmost);
    if (audit.visible || audit.topmost) {
        logf("window assertion failed phase=%s visible_hwnd=0x%llX topmost_hwnd=0x%llX",
             phase, (unsigned long long)(ULONG_PTR)audit.first_visible,
             (unsigned long long)(ULONG_PTR)audit.first_topmost);
        return false;
    }
    return true;
}

// --------------------------------------------------------------- game window
struct FindWndCtx { DWORD pid; HWND hwnd; };

static BOOL CALLBACK find_wnd_cb(HWND h, LPARAM lp)
{
    auto* ctx = reinterpret_cast<FindWndCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != ctx->pid || !IsWindowVisible(h)) return TRUE;
    char cls[64]{};
    GetClassNameA(h, cls, sizeof(cls));
    if (strcmp(cls, "CrossFire") != 0 && strcmp(cls, "CrossFireMainWnd") != 0) return TRUE;
    ctx->hwnd = h;
    return FALSE;
}

static void update_game_window()
{
    const DWORD pid = g_connected_pid;
    if (!pid) { g_game_hwnd = nullptr; return; }

    FindWndCtx ctx{ pid, nullptr };
    EnumWindows(find_wnd_cb, (LPARAM)&ctx);
    if (!ctx.hwnd) {
        // Fallback: first visible window for this pid.
        HWND h = nullptr;
        while ((h = FindWindowExW(nullptr, h, nullptr, nullptr)) != nullptr) {
            DWORD wpid = 0;
            GetWindowThreadProcessId(h, &wpid);
            if (wpid == pid && IsWindowVisible(h)) { ctx.hwnd = h; break; }
        }
    }
    g_game_hwnd = ctx.hwnd;
    if (!g_game_hwnd) return;

    // Diagnose: log CF window exstyle once so we know if it is TOPMOST.
    static bool s_logged_exstyle = false;
    if (!s_logged_exstyle) {
        s_logged_exstyle = true;
        LONG_PTR ex = GetWindowLongPtrW(g_game_hwnd, GWL_EXSTYLE);
        logf("game hwnd=0x%llX exstyle=0x%llX topmost=%d",
             (unsigned long long)(ULONG_PTR)g_game_hwnd,
             (unsigned long long)ex,
             (ex & WS_EX_TOPMOST) ? 1 : 0);
    }

    RECT cr{};
    GetClientRect(g_game_hwnd, &cr);
    POINT pt{ 0, 0 };
    ClientToScreen(g_game_hwnd, &pt);
    const float vx = (float)(pt.x - g_desktop_x);
    const float vy = (float)(pt.y - g_desktop_y);
    const float vw = (float)(cr.right  - cr.left);
    const float vh = (float)(cr.bottom - cr.top);

    AcquireSRWLockExclusive(&g_view_lock);
    g_view.x = vx; g_view.y = vy;
    if (vw > 0.0f) g_view.w = vw;
    if (vh > 0.0f) g_view.h = vh;
    ReleaseSRWLockExclusive(&g_view_lock);

    if (g_surface) g_surface->setGameHwnd(g_game_hwnd);
}

// ------------------------------------------------------------------ worker
static DWORD WINAPI data_worker(LPVOID)
{
    GameData local{};
    DWORD pid = 0;
    ULONGLONG last_check = 0, last_log = 0, last_stats = 0;
    LARGE_INTEGER qpc_freq{}, next_sample_qpc{};
    QueryPerformanceFrequency(&qpc_freq);
    DrvCounters previous_stats{};

    ULONGLONG out_of_match_since = 0;
    bool observed_match = false;
    bool match_exit_notified = false;
    bool stats_initialized = false;

    while (InterlockedCompareExchange(&g_stop, 0, 0) == 0) {
        if (!drv_is_open()) drv_open();

        const ULONGLONG now = GetTickCount64();
        if (pid && now - last_check > 2000) {
            last_check = now;
            const uint64_t cur_base = drv_base(pid);
            if (!cur_base || (local.base && cur_base != local.base)) {
                logf("process gone or PID reused, pid=%lu", pid);
                pid = 0; local = GameData{};
                g_connected_pid = 0;
            }
        }
        if (!pid) {
            DWORD found = g_expected_game_pid
                ? g_expected_game_pid : drv_find_pid();
            if (found) {
                GameData fresh{};
                if (game_connect(found, &fresh)) {
                    pid = found; local = fresh;
                    g_connected_pid = found;
                    logf("connected pid=%lu base=0x%llX", pid,
                         (unsigned long long)fresh.base);
                }
            }
            if (!pid) {
                g_connected_pid = 0;
                AcquireSRWLockExclusive(&g_lock);
                g_frame = GameData{};
                g_ar = AimResult{};
                ReleaseSRWLockExclusive(&g_lock);
                Sleep(500); continue;
            }
        }

        {
            Features f = g_features;
            features_poll(&f);
            AcquireSRWLockExclusive(&g_feat_lock);
            g_features = f;
            ReleaseSRWLockExclusive(&g_feat_lock);
            if (g_is_own_surface && g_surface) {
                static bool s_capture_excluded = false;
                if (s_capture_excluded != f.capture_exclude) {
                    s_capture_excluded = f.capture_exclude;
                    own_window_set_capture_excluded(g_surface, s_capture_excluded);
                }
            }
        }

        EspConfig esp; AimCfg aim; Features feat;
        AcquireSRWLockShared(&g_lock);
        esp = g_esp; aim = g_aim;
        ReleaseSRWLockShared(&g_lock);
        AcquireSRWLockShared(&g_feat_lock);
        feat = g_features;
        ReleaseSRWLockShared(&g_feat_lock);

        esp.enabled      = feat.esp_enabled && esp.enabled;
        esp.skeleton     = feat.skeleton_enabled && esp.skeleton;
        esp.visible_only = esp.visible_only || feat.esp_visible_only;
        aim.enabled      = feat.aimbot_enabled && aim.enabled;
        aim.auto_fire    = feat.triggerbot_enabled && aim.auto_fire;
        aim.visible_only = aim.visible_only || feat.aim_visible_only;

        LARGE_INTEGER qpc_now{};
        QueryPerformanceCounter(&qpc_now);
        int sample_hz = feat.esp_hz;
        if (sample_hz < 1) sample_hz = 1;
        if (sample_hz > 240) sample_hz = 240;
        const LONGLONG sample_period =
            qpc_freq.QuadPart > 0 ? qpc_freq.QuadPart / sample_hz : 1;
        const bool sample_data =
            next_sample_qpc.QuadPart == 0 ||
            qpc_now.QuadPart >= next_sample_qpc.QuadPart;
        if (sample_data) {
            if (pid) reader_run_scan(pid, &local);
            game_read(pid, &local, esp.head_height);
            const ULONGLONG match_state_now = GetTickCount64();
            if (local.in_game) {
                observed_match = true;
                out_of_match_since = 0;
                match_exit_notified = false;
            } else if (observed_match && !match_exit_notified) {
                if (!out_of_match_since)
                    out_of_match_since = match_state_now;
                else if (match_state_now - out_of_match_since >=
                         kMatchExitDebounceMs) {
                    match_exit_notified = true;
                    if (g_match_end_event &&
                        SetEvent(g_match_end_event)) {
                        logf("match exit confirmed; requesting loader overlay restart");
                        InterlockedExchange(&g_stop, 1);
                    } else {
                        logf("match exit confirmed but loader restart event "
                             "is unavailable; keeping overlay alive");
                    }
                }
            }
            if (pid && local.in_game) {
                vis_update(pid, &local, feat.visibility_enabled,
                           feat.is_fn_rva  ? local.base + feat.is_fn_rva  : 0,
                           feat.is_iface_rva);
            }
            next_sample_qpc.QuadPart = qpc_now.QuadPart + sample_period;
        }

        View view;
        AcquireSRWLockShared(&g_view_lock);
        view = g_view;
        ReleaseSRWLockShared(&g_view_lock);
        if (view.w <= 0.0f || view.h <= 0.0f) {
            view.w = (float)GetSystemMetrics(SM_CXSCREEN);
            view.h = (float)GetSystemMetrics(SM_CYSCREEN);
        }
        local.view_w = view.w; local.view_h = view.h;
        local.view_x = view.x; local.view_y = view.y;

        AimResult ar = aim_run(local, aim, view.w, view.h, view.x, view.y);
        AcquireSRWLockExclusive(&g_lock);
        g_frame = local;
        g_ar = ar;
        ReleaseSRWLockExclusive(&g_lock);

        if (!stats_initialized || now - last_stats >= 1000) {
            DrvCounters current_stats{};
            drv_counters_snapshot(&current_stats);
            if (stats_initialized) {
                const ULONGLONG elapsed = now - last_stats;
                auto rate = [elapsed](ULONGLONG cur, ULONGLONG prev) {
                    return elapsed ? (cur - prev) * 1000 / elapsed : 0;
                };
                DebugCounters stats{};
                stats.ioctl_per_s       = rate(current_stats.ioctl_calls,  previous_stats.ioctl_calls);
                stats.read_ioctl_per_s  = rate(current_stats.read_ioctls,  previous_stats.read_ioctls);
                stats.read_bytes_per_s  = rate(current_stats.read_bytes,   previous_stats.read_bytes);
                stats.send_input_per_s  = 0;
                stats.aim               = aim_diag_snapshot();
                HWND fg = GetForegroundWindow();
                stats.foreground_hwnd = (ULONGLONG)(ULONG_PTR)fg;
                if (fg) {
                    GetWindowThreadProcessId(fg, &stats.foreground_pid);
                    GetWindowTextA(fg, stats.foreground_title,
                                   (int)sizeof(stats.foreground_title));
                }
                AcquireSRWLockExclusive(&g_lock);
                memcpy(&g_dbg, &stats, sizeof(g_dbg));
                ReleaseSRWLockExclusive(&g_lock);

                logf("aimdiag acq=%d overshoot=%.3f residual=%.3f hold=%llums",
                     stats.aim.acq_count,
                     (double)stats.aim.avg_overshoot,
                     (double)stats.aim.avg_residual,
                     (unsigned long long)stats.aim.last_hold_ms);

                logf("kickstat cell=%s handle=%s esp_hz=%d "
                     "aim=%d trigger=%d ioctl/s=%llu read/s=%llu "
                     "read_B/s=%llu input/s=%llu "
                      "state map=\"%s\" ml=%d slots=%d lslot=%d "
                      "lfb=%d lptr=0x%llX local=%d lhp=%d scan=%d "
                      "pipe=%d/%d/%d/%d/%d/%d lobj=%d stale=%d ingame=%d "
                     "shell=0x%llX rva=0x%llX how=%d "
                     "fg_pid=%lu fg_hwnd=0x%llX fg_title=\"%s\"",
                      feat.test_cell,
                      features_handle_mode_name(feat.handle_mode), feat.esp_hz,
                      (int)feat.aimbot_enabled,
                      (int)feat.triggerbot_enabled,
                      stats.ioctl_per_s, stats.read_ioctl_per_s,
                      stats.read_bytes_per_s, stats.send_input_per_s,
                      local.map_name, local.map_len, local.raw_player_slots,
                      local.raw_local_slot,
                      local.raw_local_fallback,
                      (unsigned long long)local.raw_local_player,
                      (int)local.local_found, (int)local.local_health_ok,
                      local.scan_player_count, local.scan_vtable_ok,
                      local.scan_layout_ok, local.scan_object_getter_ok,
                      local.scan_object_ok, local.scan_position_ok,
                      local.scan_body_ok, local.scan_local_object_count,
                      local.scan_stale_player_count, (int)local.in_game,
                     (unsigned long long)local.shell,
                     (unsigned long long)local.shell_rva, local.shell_how,
                     (unsigned long)stats.foreground_pid,
                     (unsigned long long)stats.foreground_hwnd,
                     stats.foreground_title);
            }
            previous_stats = current_stats;
            last_stats = now;
            stats_initialized = true;
        }

        if (now - last_log > 5000) {
            last_log = now;
            logf("frame cam=%d players=%d local=%d hp=%d ingame=%d",
                 local.camera_ok, local.count, local.local_slot,
                 local.local_health, local.in_game ? 1 : 0);
        }
        Sleep(6);
    }
    aim_release();
    return 0;
}

// ------------------------------------------------------------------- keys
static bool g_insert_down = false;
static void process_keys()
{
    const bool down = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
    HWND foreground = GetForegroundWindow();
    DWORD fgpid = 0;
    if (foreground) GetWindowThreadProcessId(foreground, &fgpid);
    const DWORD target_pid = g_connected_pid;
    const bool game_or_menu_fg =
        (target_pid && (fgpid == target_pid || fgpid == 0)) ||
        (g_menu_open && g_surface && foreground == g_surface->hwnd()) ||
        !g_is_own_surface;
    if (down && !g_insert_down && game_or_menu_fg) {
        g_menu_open = !g_menu_open;
        g_focus_next = g_menu_open;
        logf("menu %s by Insert", g_menu_open ? "opened" : "closed");
        apply_clickthrough();
    }
    g_insert_down = down;
    if (GetAsyncKeyState(VK_END) & 0x8000) PostQuitMessage(0);
}

static void update_fps()
{
    static LARGE_INTEGER freq{}, start{};
    static uint64_t frames = 0;
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
    }
    ++frames;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const int64_t elapsed = now.QuadPart - start.QuadPart;
    if (elapsed >= freq.QuadPart) {
        g_fps = (float)((double)frames * freq.QuadPart / elapsed);
        frames = 0; start = now;
    }
}

// ------------------------------------------------------------------ render
static void render_frame()
{
    FrameInfo fi{};
    if (!g_surface || !g_surface->beginFrame(fi)) return;

    get_input_capture().perFrame(g_surface->hwnd(), fi.w, fi.h);

    g_surface->imguiNewFrame();
    ImGui_ImplWin32_NewFrame();
    if (!g_is_own_surface)
        ImGui::GetIO().DisplaySize = ImVec2((float)fi.w, (float)fi.h);
    get_input_capture().feedImGui();
    ImGui::NewFrame();
    get_input_capture().drawCursor(ImGui::GetForegroundDrawList());

    GameData gd; EspConfig esp; AimCfg aim; AimResult ar;
    DebugCounters dbg{};
    AcquireSRWLockShared(&g_lock);
    gd = g_frame; esp = g_esp; aim = g_aim; ar = g_ar;
    dbg = g_dbg;
    ReleaseSRWLockShared(&g_lock);

    View view;
    AcquireSRWLockShared(&g_view_lock);
    view = g_view;
    ReleaseSRWLockShared(&g_view_lock);

    const float vw = g_is_own_surface && view.w > 0.0f ? view.w : (float)fi.w;
    const float vh = g_is_own_surface && view.h > 0.0f ? view.h : (float)fi.h;
    // Discord's composition visual is already offset to the game's client
    // origin; own-surface coordinates remain virtual-desktop relative.
    esp.vp_x = g_is_own_surface ? view.x : 0.0f;
    esp.vp_y = g_is_own_surface ? view.y : 0.0f;

    Features feat_hud;
    AcquireSRWLockShared(&g_feat_lock);
    feat_hud = g_features;
    ReleaseSRWLockShared(&g_feat_lock);
    esp.enabled = esp.enabled && feat_hud.esp_enabled;
    esp.visible_only = esp.visible_only || feat_hud.esp_visible_only;
    aim.visible_only = aim.visible_only || feat_hud.aim_visible_only;
    esp.skeleton = esp.skeleton && feat_hud.skeleton_enabled;

    if (gd.connected && gd.in_game && gd.camera_ok)
        esp_draw_frame(ImGui::GetBackgroundDrawList(), gd, esp, vw, vh);
    if (gd.connected && gd.in_game && gd.camera_ok)
        esp_draw_target_line(ImGui::GetBackgroundDrawList(), gd, esp, vw, vh, ar.target_slot);
    if (gd.connected && gd.in_game && gd.camera_ok && aim.enabled &&
        aim.draw_fov && aim.fov_px > 0.0f) {
        float cx = 0.0f, cy = 0.0f;
        cf_view_center(gd.cam, vw, vh, esp.vp_x, esp.vp_y, cx, cy);
        ImGui::GetBackgroundDrawList()->AddCircle(
            ImVec2(cx, cy), aim.fov_px, IM_COL32(255, 255, 255, 45), 0, 1.2f);
    }

    if (!g_hide_watermark) {
        const char* sname = g_surface_label;
        const bool no_focus = aim.enabled && gd.connected && gd.pid != 0 &&
                              dbg.foreground_pid != 0 &&
                              dbg.foreground_pid != gd.pid;
        char status[224];
        if (g_is_own_surface && !g_stream_anchor_visible)
            snprintf(status, sizeof(status), "modo stream aguardando o overlay do Discord");
        else if (!gd.connected)
            snprintf(status, sizeof(status), "crossfire: aguardando...   surface=%s", sname);
        else if (!gd.in_game)
            snprintf(status, sizeof(status),
                     "pid %lu  partida nao validada: mapa=%s slots=%d local=%d/%d   surface=%s",
                     (unsigned long)gd.pid, gd.map_name[0] ? gd.map_name : "-",
                     gd.raw_player_slots, gd.raw_local_slot,
                     gd.local_found ? 1 : 0, sname);
        else if (!gd.camera_ok)
            snprintf(status, sizeof(status),
                     "pid %lu  camera indisponivel   surface=%s",
                     (unsigned long)gd.pid, sname);
        else
            snprintf(status, sizeof(status),
                     "pid %lu  jogadores %d  %.0f fps   surface=%s",
                     (unsigned long)gd.pid, gd.count, g_fps, sname);

        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        const ImVec2 ts = ImGui::CalcTextSize(status);
        bg->AddRectFilled(ImVec2(8, 8), ImVec2(14 + ts.x + 6, 30),
                          IM_COL32(10, 10, 12, 190), 4.0f);
        bg->AddText(ImVec2(14, 13), IM_COL32(190, 190, 195, 235), status);

        if (no_focus) {
            const ImVec2 ns = ImGui::CalcTextSize("SEM FOCO");
            const float nx = 14 + ts.x + 12;
            bg->AddRectFilled(ImVec2(nx, 8), ImVec2(nx + ns.x + 10, 30),
                              IM_COL32(125, 20, 20, 225), 4.0f);
            bg->AddText(ImVec2(nx + 5, 13), IM_COL32(255, 225, 225, 255),
                        "SEM FOCO");
        }
    }

    if (feat_hud.debug_hud) {
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        const float lh = ImGui::GetTextLineHeight();
        float hy = 36.0f;
        const ImU32 tcol  = IM_COL32(220, 220, 90, 230);
        const ImU32 gcol  = IM_COL32(90, 230, 90, 220);
        const ImU32 rcol  = IM_COL32(230, 90, 90, 220);
        const ImU32 bgcol = IM_COL32(10, 10, 12, 180);

        for (int i = 0; gd.in_game && i < gd.count && i < 8; ++i) {
            const Player& p = gd.players[i];
            if (!p.valid) continue;
            char row[128];
            char hp[8];
            int bv = 0;
            for (int b = 0; b < CF_MAX_BONES; ++b) if (p.bone_ok[b]) ++bv;
            if (p.health_real) snprintf(hp, sizeof(hp), "%3d", p.health);
            else               snprintf(hp, sizeof(hp), " --");
            const char* vis_str = p.is_local ? "LOC"
                                : (vis_apc_err(i) ? "ERR"
                                : (p.visible     ? "1" : "0"));
            snprintf(row, sizeof(row), "[%2d] %s  hp=%s  bones=%2d/%d  vis=%s  %s%s",
                      p.slot, p.team == 1 ? "GR" : (p.team == 2 ? "BL" : "??"),
                      hp, bv, gd.profile == 1 ? cf_skeleton::kNodeCount : 0,
                      vis_str,
                      p.name[0] ? p.name : "?",
                      p.dead ? " DEAD" : "");
            const ImVec2 ts = ImGui::CalcTextSize(row);
            bg->AddRectFilled(ImVec2(8, hy - 1), ImVec2(14 + ts.x + 6, hy + lh + 1), bgcol, 2.0f);
            bg->AddText(ImVec2(12, hy),
                        p.dead ? rcol : (p.is_local ? tcol : gcol), row);
            hy += lh + 2.0f;
        }

        char frow[256];
        snprintf(frow, sizeof(frow),
                 "cell=%s handle=%s esp=%dHz aim=%d trg=%d",
                 feat_hud.test_cell,
                 features_handle_mode_name(feat_hud.handle_mode), feat_hud.esp_hz,
                 (int)feat_hud.aimbot_enabled,
                 (int)feat_hud.triggerbot_enabled);
        const ImVec2 fts = ImGui::CalcTextSize(frow);
        bg->AddRectFilled(ImVec2(8, hy - 1), ImVec2(14 + fts.x + 6, hy + lh + 1), bgcol, 2.0f);
        bg->AddText(ImVec2(12, hy), IM_COL32(140, 180, 240, 220), frow);
        hy += lh + 2.0f;

        char c1[256];
        snprintf(c1, sizeof(c1),
                 "ioctl/s=%llu readIOCTL/s=%llu read_B/s=%llu",
                 (unsigned long long)dbg.ioctl_per_s,
                 (unsigned long long)dbg.read_ioctl_per_s,
                 (unsigned long long)dbg.read_bytes_per_s);
        const ImVec2 c1s = ImGui::CalcTextSize(c1);
        bg->AddRectFilled(ImVec2(8, hy - 1), ImVec2(14 + c1s.x + 6, hy + lh + 1), bgcol, 2.0f);
        bg->AddText(ImVec2(12, hy), IM_COL32(140, 210, 240, 220), c1);
        hy += lh + 2.0f;

        char c2[256];
        snprintf(c2, sizeof(c2),
                 "input/s=%llu  fg_pid=%lu  fg_hwnd=0x%llX",
                 (unsigned long long)dbg.send_input_per_s,
                 (unsigned long)dbg.foreground_pid,
                 (unsigned long long)dbg.foreground_hwnd);
        const ImVec2 c2s = ImGui::CalcTextSize(c2);
        bg->AddRectFilled(ImVec2(8, hy - 1), ImVec2(14 + c2s.x + 6, hy + lh + 1), bgcol, 2.0f);
        bg->AddText(ImVec2(12, hy), IM_COL32(140, 210, 240, 220), c2);
        hy += lh + 2.0f;

        char c3[160];
        snprintf(c3, sizeof(c3), "foreground: %s", dbg.foreground_title);
        const ImVec2 c3s = ImGui::CalcTextSize(c3);
        bg->AddRectFilled(ImVec2(8, hy - 1), ImVec2(14 + c3s.x + 6, hy + lh + 1), bgcol, 2.0f);
        bg->AddText(ImVec2(12, hy), IM_COL32(140, 210, 240, 220), c3);
        hy += lh + 2.0f;

        char c4[128];
        snprintf(c4, sizeof(c4), "aim: acq=%d overshoot=%.2f residual=%.2f hold=%llums",
                 dbg.aim.acq_count,
                 (double)dbg.aim.avg_overshoot, (double)dbg.aim.avg_residual,
                 (unsigned long long)dbg.aim.last_hold_ms);
        const ImVec2 c4s = ImGui::CalcTextSize(c4);
        bg->AddRectFilled(ImVec2(8, hy - 1), ImVec2(14 + c4s.x + 6, hy + lh + 1), bgcol, 2.0f);
        bg->AddText(ImVec2(12, hy), IM_COL32(190, 240, 140, 220), c4);
    }

    if (g_menu_open) {
        if (g_focus_next) { ImGui::SetNextWindowFocus(); g_focus_next = false; }
        menu_set_device(g_surface->d3d11_device());
        menu_draw(gd, esp, aim, feat_hud, ar,
                  g_hide_watermark, g_stream_mode, g_menu_open, g_fps);
        if (!g_menu_open) {
            apply_clickthrough();
            menu_clear_hit_bounds();
            g_menu_screen_rect_valid = false;
        } else {
            update_menu_screen_rect();
            if (g_menu_screen_rect_valid) {
                RECT mr{ g_menu_screen_rect.left, g_menu_screen_rect.top,
                         g_menu_screen_rect.right, g_menu_screen_rect.bottom };
                g_surface->setMenuScreenRect(mr);
            }
            g_surface->setMenuHitTest(cursor_inside_menu());
        }
        AcquireSRWLockExclusive(&g_feat_lock);
        g_features.esp_hz = feat_hud.esp_hz;
        ReleaseSRWLockExclusive(&g_feat_lock);
        AcquireSRWLockExclusive(&g_lock);
        g_aim = aim;
        g_esp = esp;
        ReleaseSRWLockExclusive(&g_lock);
    }

    ImGui::Render();
    g_surface->endFrame();
}

// ---------------------------------------------------------------- surface init
static bool place_owned_surface()
{
    if (!g_surface || !g_is_own_surface) return false;
    own_window_resize(g_surface, (UINT)g_desktop_w, (UINT)g_desktop_h);
    return SetWindowPos(g_surface->hwnd(), nullptr,
                        g_desktop_x, g_desktop_y, g_desktop_w, g_desktop_h,
                        SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW) != FALSE;
}

static bool init_surface_mode(bool stream_mode)
{
    if (!discord_process_running()) {
        logf("Discord.exe is not running; refusing to create a surface");
        return false;
    }

    if (stream_mode) {
        if (!discord_overlay_available(g_game_hwnd)) {
            logf("Stream Mode needs the visible Discord Overlay anchored to CrossFire");
            return false;
        }
        IOverlaySurface* own = make_own_window_surface();
        if (!own || !own->init(g_game_hwnd)) {
            if (own) { own->shutdown(); delete own; }
            logf("Stream Mode owned surface initialization failed");
            return false;
        }
        if (!own_window_set_capture_excluded(own, true)) {
            const DWORD error = GetLastError();
            own->shutdown();
            delete own;
            logf("Stream Mode capture exclusion failed err=%lu; staying on Discord surface",
                 (unsigned long)error);
            return false;
        }
        g_surface = own;
        g_is_own_surface = true;
        g_surface_stream_mode = true;
        g_stream_anchor_visible = true;
        snprintf(g_surface_label, sizeof(g_surface_label), "stream-own");
        menu_set_theme();
        logf("surface=stream-own capture_excluded=1 Discord anchor verified");
        return true;
    }

    IOverlaySurface* disc = make_discord_overlay_surface();
    if (disc && disc->init(g_game_hwnd)) {
        g_surface = disc;
        g_is_own_surface = false;
        g_surface_stream_mode = false;
        snprintf(g_surface_label, sizeof(g_surface_label), "%s", disc->name());
        menu_set_theme();
        logf("surface=%s", g_surface_label);
        return true;
    }
    if (disc) { disc->shutdown(); delete disc; }
    logf("Discord surface initialization failed; no standalone fallback is allowed");
    return false;
}

static void save_live_menu_config()
{
    EspConfig esp{};
    AimCfg aim{};
    AcquireSRWLockShared(&g_lock);
    esp = g_esp;
    aim = g_aim;
    ReleaseSRWLockShared(&g_lock);
    menu_save_config(esp, aim, g_hide_watermark, g_stream_mode);
}

static bool init_surface()
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ImGui_ImplWin32_EnableDpiAwareness();

    if (g_stream_mode) {
        if (init_surface_mode(true)) return true;
        g_stream_mode = false;
        save_live_menu_config();
        logf("Stream Mode unavailable; saved preference off and using Discord surface");
    }
    return init_surface_mode(false);
}

static bool switch_surface_mode()
{
    const bool wanted = g_stream_mode;
    if (wanted == g_surface_stream_mode) return true;
    if (!discord_overlay_available(g_game_hwnd)) {
        g_stream_mode = g_surface_stream_mode;
        save_live_menu_config();
        logf("surface switch refused: Discord Overlay anchor is not available");
        return false;
    }

    const bool previous = g_surface_stream_mode;
    if (g_surface) {
        g_surface->setMenuOpen(false);
        g_surface->shutdown();
        delete g_surface;
        g_surface = nullptr;
    }

    if (init_surface_mode(wanted)) {
        if (g_is_own_surface && !place_owned_surface()) {
            logf("owned surface placement failed err=%lu",
                 (unsigned long)GetLastError());
            g_surface->shutdown();
            delete g_surface;
            g_surface = nullptr;
            g_is_own_surface = false;
            g_surface_stream_mode = false;
        } else {
            if (g_surface) {
                g_surface->setGameHwnd(g_game_hwnd);
                g_surface->setMenuOpen(g_menu_open);
            }
            apply_clickthrough();
            g_menu_screen_rect_valid = false;
            g_focus_next = g_menu_open;
            return true;
        }
    }

    if (init_surface_mode(previous)) {
        if (g_is_own_surface) place_owned_surface();
        if (g_surface) {
            g_surface->setGameHwnd(g_game_hwnd);
            g_surface->setMenuOpen(g_menu_open);
        }
        g_stream_mode = previous;
        save_live_menu_config();
        apply_clickthrough();
        g_menu_screen_rect_valid = false;
        g_focus_next = g_menu_open;
        return false;
    }

    logf("could not restore either overlay surface after mode switch");
    InterlockedExchange(&g_stop, 1);
    PostQuitMessage(0);
    return false;
}

static void update_stream_anchor()
{
    if (!g_is_own_surface || !g_surface) return;
    const ULONGLONG now = GetTickCount64();
    if (now - g_last_anchor_check < 250) return;
    g_last_anchor_check = now;

    const bool available = discord_overlay_available(g_game_hwnd);
    if (available == g_stream_anchor_visible) return;
    g_stream_anchor_visible = available;
    ShowWindow(g_surface->hwnd(), available ? SW_SHOWNOACTIVATE : SW_HIDE);
    if (available) place_owned_surface();
    logf("Stream Mode Discord anchor %s; owned surface %s",
         available ? "available" : "missing",
         available ? "shown" : "hidden");
}

static void cleanup()
{
    InterlockedExchange(&g_stop, 1);
    if (g_shutdown_event) SetEvent(g_shutdown_event);
    if (g_worker) {
        WaitForSingleObject(g_worker, INFINITE);
        CloseHandle(g_worker); g_worker = nullptr;
    }
    if (g_lifecycle_worker) {
        WaitForSingleObject(g_lifecycle_worker, INFINITE);
        CloseHandle(g_lifecycle_worker); g_lifecycle_worker = nullptr;
    }
    if (g_surface) { g_surface->shutdown(); delete g_surface; g_surface = nullptr; }
    drv_close();
    if (g_game_watch) { CloseHandle(g_game_watch); g_game_watch = nullptr; }
    if (g_shutdown_event) {
        CloseHandle(g_shutdown_event);
        g_shutdown_event = nullptr;
    }
    if (g_match_end_event) {
        CloseHandle(g_match_end_event);
        g_match_end_event = nullptr;
    }
    if (g_mutex) CloseHandle(g_mutex);
    if (g_log)   fclose(g_log);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    g_features = features_load();
    menu_load_config(g_esp, g_aim, g_hide_watermark, g_stream_mode);
    get_input_capture().setFlags(CaptureFlags{});

    g_mutex = CreateMutexW(nullptr, FALSE, L"Local\\AudioDeviceGraphIsolation.Instance");
    if (!g_mutex) return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(g_mutex); return 0; }

    if (!discord_process_running()) {
        MessageBoxW(nullptr,
            L"O Discord precisa estar aberto antes de iniciar o overlay do CrossFire.",
            L"Overlay CrossFire", MB_ICONERROR);
        CloseHandle(g_mutex); g_mutex = nullptr;
        return 1;
    }

    if (!drv_open()) {
        MessageBoxW(nullptr,
            L"Nao foi possivel abrir a interface do driver do CrossFire.\n"
            L"Verifique se os drivers do CrossFire ja estao carregados.",
            L"Overlay CrossFire", MB_ICONERROR);
        CloseHandle(g_mutex); g_mutex = nullptr;
        return 1;
    }

    g_expected_game_pid = drv_find_pid();
    if (!g_expected_game_pid) {
        MessageBoxW(nullptr,
            L"O CrossFire precisa estar aberto antes de iniciar o overlay.",
            L"Overlay CrossFire", MB_ICONERROR);
        drv_close();
        CloseHandle(g_mutex); g_mutex = nullptr;
        return 1;
    }
    g_game_watch = OpenProcess(SYNCHRONIZE, FALSE, g_expected_game_pid);
    if (!g_game_watch) {
        MessageBoxW(nullptr,
            L"Nao foi possivel monitorar o processo do CrossFire. O overlay nao vai iniciar.",
            L"Overlay CrossFire", MB_ICONERROR);
        drv_close();
        CloseHandle(g_mutex); g_mutex = nullptr;
        return 1;
    }

    g_shutdown_event = CreateEventW(
        nullptr, TRUE, FALSE, L"Local\\BrasaCrossFireOverlay.Stop");
    if (!g_shutdown_event) {
        MessageBoxW(nullptr, L"Nao foi possivel criar o monitor de ciclo de vida.",
                    L"Overlay CrossFire", MB_ICONERROR);
        cleanup();
        return 1;
    }
    g_match_end_event = OpenEventW(
        EVENT_MODIFY_STATE, FALSE,
        L"Local\\BrasaCrossFireOverlay.MatchEnded");
    if (!g_match_end_event)
        logf("loader match-restart event unavailable err=%lu",
             (unsigned long)GetLastError());
    g_ui_thread_id = GetCurrentThreadId();
    g_lifecycle_worker = CreateThread(
        nullptr, 0, lifecycle_worker, nullptr, 0, nullptr);
    if (!g_lifecycle_worker) {
        logf("lifecycle monitor thread creation failed");
        cleanup();
        return 1;
    }

    logf("driver opened build=%lu", drv_build_id());
    aim_input_init();
    visapc_open();

    // Retry transient surface failures, but never switch to a standalone window.
    while (!init_surface()) {
        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) {
            cleanup();
            return 0;
        }
        logf("no surface available; retrying in 1s (driver remains open)");
        Sleep(1000);
        if (!drv_is_open() && !drv_open()) {
            logf("driver device unavailable; exiting");
            cleanup();
            return 1;
        }
    }
    if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) {
        cleanup();
        return 0;
    }

    // Record virtual desktop geometry for the explicit legacy surface only.
    g_desktop_x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    g_desktop_y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g_desktop_w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    g_desktop_h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (g_desktop_w < 1) g_desktop_w = GetSystemMetrics(SM_CXSCREEN);
    if (g_desktop_h < 1) g_desktop_h = GetSystemMetrics(SM_CYSCREEN);

    if (g_is_own_surface) place_owned_surface();

    if (!g_is_own_surface && !audit_owned_windows("startup")) {
        // Diagnostic only: never terminate for this.  The Discord surface
        // creates no visible or topmost top-level window, so a hit here is a
        // logged regression to fix, not a reason to exit.
        logf("startup window assertion hit: owned top-level window is visible "
             "or WS_EX_TOPMOST (continuing)");
    }

    // Init view to full screen; update_game_window() will narrow it once found.
    {
        AcquireSRWLockExclusive(&g_view_lock);
        g_view.x = 0; g_view.y = 0;
        g_view.w = (float)g_desktop_w;
        g_view.h = (float)g_desktop_h;
        ReleaseSRWLockExclusive(&g_view_lock);
    }

    g_worker = CreateThread(nullptr, 0, data_worker, nullptr, 0, nullptr);
    if (!g_worker) {
        logf("worker thread creation failed; exiting cleanly");
        cleanup();
        return 0;
    }

    MSG msg{};
    int tick = 0;
    ULONGLONG last_window_audit = 0;
    while (true) {
        if (InterlockedCompareExchange(&g_stop, 0, 0) != 0) goto done;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) goto done;
        }

        update_fps();

        const ULONGLONG now = GetTickCount64();
        if (now - last_window_audit >= 1000) {
            last_window_audit = now;
            if (!g_is_own_surface && !audit_owned_windows("runtime")) {
                // Diagnostic only; keep the overlay running.
                logf("runtime window assertion hit (continuing)");
            }
        }

        // Update game window vp offset every 8 ticks (~50ms at 160fps).
        if ((tick++ & 7) == 0)
            update_game_window();

        update_stream_anchor();
        process_keys();
        render_frame();
        if (g_stream_mode != g_surface_stream_mode)
            switch_surface_mode();
    }

done:
    cleanup();
    return 0;
}
