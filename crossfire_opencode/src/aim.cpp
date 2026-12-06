// Aimbot / triggerbot. Mouse input only - no writes to the game's view angles.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <time.h>
#include "aim.h"
#include "game.h"
#include "skeleton.h"

// kdrv4mc mouclass injector — inlined to avoid MOD_ENTRY redefinition with driver_io.h
#define IOCTL_KDRV4MC_INJECT 0x222020u
#pragma pack(push, 1)
struct Kdrv4McMv  { INT32 dx, dy; USHORT buttons, _pad; };
struct Kdrv4McPkt { ULONG count; LONG status; ULONG _rsvd; Kdrv4McMv moves[64]; };
#pragma pack(pop)

static bool      g_lmb_down      = false;
static ULONGLONG g_lmb_down_at   = 0;
static ULONGLONG g_last_move_at  = 0;  // rate-limit: min 8ms between SendInput moves
static ULONGLONG g_switch_lock   = 0;  // target-switch latency (60-120ms)
static int       g_prev_target   = -1;
static int       g_trigger_delay = 0;  // randomized per-trigger-event
static volatile LONG64 g_sendinput_total = 0;
// cooldown after game comes back to fg: mitigates instant-snap detection.
static ULONGLONG g_fg_return_at  = 0;
static DWORD     g_prev_fg_pid   = 0;

enum class InputPath { None, DriverMouClass, SendInputAbsolute };
static InputPath g_input_path = InputPath::None;
static bool      g_move_failed = false;
static HANDLE    g_mc_handle   = INVALID_HANDLE_VALUE;

static void aim_log(const char* fmt, ...)
{
    FILE* f = fopen("audiosvc_diag.log", "ab");
    if (!f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d] [Aim] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void aim_input_init()
{
    g_move_failed = false;
    g_mc_handle = CreateFileW(L"\\\\.\\Kdrv4Mc",
                              GENERIC_READ | GENERIC_WRITE, 0,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_mc_handle != INVALID_HANDLE_VALUE) {
        g_input_path = InputPath::DriverMouClass;
        aim_log("input_path=mouclass-inject device=Kdrv4Mc");
    } else {
        g_input_path = InputPath::SendInputAbsolute;
        aim_log("input_path=sendinput-absolute reason=kdrv4mc-unavailable err=%lu",
                (unsigned long)GetLastError());
    }
}

static bool send_input_counted(INPUT* input)
{
    const UINT sent = SendInput(1, input, sizeof(*input));
    if (sent) InterlockedExchangeAdd64(&g_sendinput_total, sent);
    return sent == 1;
}

ULONGLONG aim_sendinput_total()
{
    return (ULONGLONG)InterlockedCompareExchange64(&g_sendinput_total, 0, 0);
}

// Seeded once; rand() is fine here — no crypto needed.
static bool g_rand_seeded = false;
static void ensure_seed() { if (!g_rand_seeded) { srand((unsigned)time(nullptr)); g_rand_seeded = true; } }

static DWORD foreground_pid()
{
    HWND fg = GetForegroundWindow();
    if (!fg) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid;
}

static void mouse_move(int dx, int dy)
{
    if (g_move_failed) return;
    if (dx == 0 && dy == 0) return;

    if (g_input_path == InputPath::DriverMouClass) {
        Kdrv4McPkt pkt{};
        pkt.count      = 1;
        pkt.moves[0].dx = dx;
        pkt.moves[0].dy = dy;
        DWORD bytes = 0;
        if (!DeviceIoControl(g_mc_handle, IOCTL_KDRV4MC_INJECT,
                             &pkt, sizeof(pkt), &pkt, sizeof(pkt),
                             &bytes, nullptr)) {
            g_move_failed = true;
            aim_log("mouclass inject FAILED err=%lu; movement stopped",
                    (unsigned long)GetLastError());
        }
        return;
    }

    if (g_input_path != InputPath::SendInputAbsolute) return;

    POINT cur{};
    if (!GetCursorPos(&cur)) return;

    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw < 2 || vh < 2) return;

    int tx = cur.x + dx;
    int ty = cur.y + dy;
    if (tx < vx) tx = vx;
    if (tx > vx + vw - 1) tx = vx + vw - 1;
    if (ty < vy) ty = vy;
    if (ty > vy + vh - 1) ty = vy + vh - 1;

    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = (LONG)(((double)(tx - vx) * 65535.0) / (double)(vw - 1));
    in.mi.dy = (LONG)(((double)(ty - vy) * 65535.0) / (double)(vh - 1));
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE |
                    MOUSEEVENTF_VIRTUALDESK;

    if (!send_input_counted(&in)) {
        g_move_failed = true;
        aim_log("input_path=sendinput-absolute FAILED err=%lu; "
                "movement stopped (no silent fallback)",
                (unsigned long)GetLastError());
    }
}

static void mouse_button(DWORD flag)
{
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    send_input_counted(&in);
}

void aim_release()
{
    if (g_lmb_down) {
        mouse_button(MOUSEEVENTF_LEFTUP);
        g_lmb_down = false;
    }
}

static bool key_is_down(int vk)
{
    return vk > 0 && (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static int choose_hitbox(uint32_t mask)
{
    int count = 0;
    for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone)
        if (mask & (1u << bone)) ++count;
    if (!count) return CF_BONE_HEAD;

    int pick = rand() % count;
    for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone) {
        if (!(mask & (1u << bone))) continue;
        if (pick-- == 0) return bone;
    }
    return CF_BONE_HEAD;
}

// Best candidate: smallest pixel distance to the crosshair (mode 0) or closest
// in world space (mode 1). Teammates and the local player are skipped.
static int pick_target(const GameData& gd, const AimCfg& cfg,
                       int selected_bone, float sw, float sh, float vx, float vy,
                       float& out_sx, float& out_sy, float& out_err)
{
    float cx = 0.0f, cy = 0.0f;
    cf_view_center(gd.cam, sw, sh, vx, vy, cx, cy);
    const float max_err = cfg.fov_px;

    int best = -1;
    float best_score = 1e9f;

    for (int i = 0; i < gd.count; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.dead || p.is_local) continue;
        if (cfg.ignore_teammates && gd.local_team > 0 && p.team == gd.local_team) continue;
        if (cfg.visible_only && !p.visible) continue;

        // The activation chooses one selected joint and keeps it for its life.
        Vector3 aim_point{};
        if (selected_bone >= 0 && selected_bone < cf_skeleton::kNodeCount &&
            p.bone_ok[selected_bone] &&
            cf_finite3(p.bones[selected_bone])) {
            aim_point = p.bones[selected_bone];
        } else if (selected_bone == CF_BONE_HEAD && cf_finite3(p.head)) {
            aim_point = p.head;
        } else {
            continue;
        }
        float sx = 0, sy = 0, depth = 0;
        if (!cf_world_to_screen(aim_point, gd.cam, sw, sh, vx, vy, sx, sy, depth))
            continue;
        if (depth <= 1.0f) continue;

        const float dx = sx - cx;
        const float dy = sy - cy;
        const float err = sqrtf(dx * dx + dy * dy);
        if (err > max_err) continue;

        const float score = (cfg.target_mode == 1) ? p.dist : err;
        if (score < best_score) {
            best_score = score;
            best = i;
            out_sx = sx;
            out_sy = sy;
            out_err = err;
        }
    }
    return best;
}

AimResult aim_run(const GameData& gd, const AimCfg& cfg,
                  float sw, float sh, float vx, float vy)
{
    AimResult res{};
    static bool latch = false;
    static bool was_down = false;
    static bool activation_active = false;
    static int activation_bone = CF_BONE_HEAD;
    const bool down = cfg.enabled && key_is_down(cfg.key);
    if (cfg.toggle_mode) {
        if (down && !was_down) latch = !latch;
        was_down = down;
        res.key_down = latch;
    } else {
        latch = false;
        was_down = down;
        res.key_down = down;
    }
    if (!cfg.enabled) {
        latch = false;
        was_down = false;
        res.key_down = false;
    }

    if (res.key_down && !activation_active) {
        ensure_seed();
        activation_bone = choose_hitbox(cfg.hitbox_mask);
        activation_active = true;
    } else if (!res.key_down) {
        activation_active = false;
    }
    res.active_hitbox = activation_active ? activation_bone : -1;

    if (!cfg.enabled || !gd.in_game || gd.local_slot < 0 ||
        !gd.cam.valid || sw <= 0.0f || sh <= 0.0f) {
        aim_release();
        return res;
    }

    // Keep the mouse under our control only while the game owns the foreground.
    // fg==0 means exclusive-fullscreen/iconic CF window — treat as game in fg.
    const DWORD fg_pid = foreground_pid();
    if (fg_pid != 0 && fg_pid != gd.pid) {
        aim_release();
        g_fg_return_at = 0; // mark: game not in fg
        g_prev_fg_pid  = fg_pid;
        return res;
    }
    // After tabbing back in, hold off 2.5s (2000-3000ms random) before firing.
    const ULONGLONG now_fg = GetTickCount64();
    if (g_prev_fg_pid != 0 && g_prev_fg_pid != gd.pid && g_fg_return_at == 0) {
        g_fg_return_at = now_fg + 2000 + (ULONGLONG)(rand() % 1001);
    }
    g_prev_fg_pid = fg_pid;
    if (g_fg_return_at && now_fg < g_fg_return_at) {
        aim_release();
        return res;
    }
    g_fg_return_at = 0;

    // Standalone triggerbot: fires when trigger key is held (or toggled) and
    // any enemy head is under the crosshair. No mouse movement — trigger only.
    static bool trig_latch = false;
    static bool trig_was_down = false;
    bool trig_active = false;
    if (cfg.auto_fire) {
        const bool trig_down = key_is_down(cfg.trigger_key);
        if (cfg.trigger_toggle) {
            if (trig_down && !trig_was_down) trig_latch = !trig_latch;
            trig_was_down = trig_down;
            trig_active = trig_latch;
        } else {
            trig_latch = false;
            trig_was_down = trig_down;
            trig_active = trig_down;
        }
    } else {
        trig_latch = false;
        trig_was_down = false;
    }
    if (!res.key_down && trig_active) {
        float tsx = 0, tsy = 0, terr = 0;
        const int tslot = pick_target(gd, cfg, CF_BONE_HEAD,
                                      sw, sh, vx, vy, tsx, tsy, terr);
        if (tslot >= 0 && terr <= cfg.trigger_radius) {
            const ULONGLONG tnow = GetTickCount64();
            if (!g_lmb_down) {
                ensure_seed();
                g_trigger_delay = 20 + (rand() % 51);
                mouse_button(MOUSEEVENTF_LEFTDOWN);
                g_lmb_down = true;
                g_lmb_down_at = tnow;
            } else if ((int)(tnow - g_lmb_down_at) >= g_trigger_delay) {
                mouse_button(MOUSEEVENTF_LEFTUP);
                g_lmb_down = false;
            }
            res.target_slot = tslot;
            res.firing = true;
        } else {
            aim_release();
        }
        return res;
    }

    if (!res.key_down) {
        aim_release();
        return res;
    }

    float sx = 0, sy = 0, err = 0;
    const int slot = pick_target(gd, cfg, activation_bone,
                                 sw, sh, vx, vy, sx, sy, err);
    res.target_slot = slot;
    if (slot < 0) {
        aim_release();
        return res;
    }

    float cx = 0.0f, cy = 0.0f;
    cf_view_center(gd.cam, sw, sh, vx, vy, cx, cy);
    ensure_seed();

    // Target-switch latency: when the best target changes, hold off 60-120ms
    // before moving toward the new one (mimics human reaction time).
    const ULONGLONG move_now = GetTickCount64();
    if (slot != g_prev_target) {
        if (g_switch_lock == 0)
            g_switch_lock = move_now + 60 + (rand() % 61); // 60-120ms
        g_prev_target = slot;
    }
    if (move_now < g_switch_lock) {
        aim_release();
        return res;
    }
    g_switch_lock = 0;

    // Rate limit: max one SendInput per 8ms to avoid microsecond-precise input.
    if (move_now - g_last_move_at < 8) {
        aim_release();
        return res;
    }

    // Occasional tick skip (~6% of ticks — humanises cadence).
    if ((rand() % 100) < 6) {
        aim_release();
        return res;
    }

    float dx = sx - cx;
    float dy = sy - cy;

    // Smoothed step + per-frame jitter (0.90..1.10 of movement).
    // cfg.smooth is the slider value: 0 = instant/snap, 1 = maximum smoothing
    // (slowest approach).  The movement gain is therefore the inverse.
    float gain = 1.0f - cfg.smooth;
    if (gain < 0.02f) gain = 0.02f;
    if (gain > 1.0f)  gain = 1.0f;

    const float jitter = 0.90f + (float)(rand() % 21) / 100.0f; // 0.90..1.10
    float mx = dx * gain * jitter;
    float my = dy * gain * jitter;

    // Small random overshoot (1-3px) every ~15 ticks, then corrects next tick.
    if ((rand() % 15) == 0) {
        const float os = 1.0f + (float)(rand() % 3);
        const float len = sqrtf(dx*dx + dy*dy);
        if (len > 1.0f) { mx += dx / len * os; my += dy / len * os; }
    }

    if (mx > cfg.max_step)  mx =  cfg.max_step;
    if (mx < -cfg.max_step) mx = -cfg.max_step;
    if (my > cfg.max_step)  my =  cfg.max_step;
    if (my < -cfg.max_step) my = -cfg.max_step;

    const int ix = (int)lroundf(mx);
    const int iy = (int)lroundf(my);
    if (ix != 0 || iy != 0) {
        mouse_move(ix, iy);
        g_last_move_at = move_now;
    }

    // Triggerbot: random 20-70ms delay (not a fixed constant).
    if (cfg.auto_fire && err <= cfg.trigger_radius) {
        if (!g_lmb_down) {
            g_trigger_delay = 20 + (rand() % 51); // 20-70ms
            mouse_button(MOUSEEVENTF_LEFTDOWN);
            g_lmb_down    = true;
            g_lmb_down_at = move_now;
        } else if ((int)(move_now - g_lmb_down_at) >= g_trigger_delay) {
            mouse_button(MOUSEEVENTF_LEFTUP);
            g_lmb_down = false;
        }
        res.firing = true;
    } else {
        aim_release();
    }
    return res;
}
