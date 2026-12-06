// OverlayStateMachine — detects the CrossFire game window and tracks geometry/state.
// It does not install WinEvent hooks or manipulate z-order.
// All Win32 window logic lives here; rendering is in OwnWindowSurface / DiscordOverlaySurface.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdarg.h>
#include "OverlayStateMachine.hpp"

// ── module-static log ─────────────────────────────────────────────────────────
static FILE* s_log = nullptr;
static void smlog(const char* fmt, ...)
{
    if (!s_log) s_log = fopen("audiosvc_diag.log", "ab");
    if (!s_log) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(s_log, "[%02d:%02d:%02d] [SM] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap; va_start(ap, fmt); vfprintf(s_log, fmt, ap); va_end(ap);
    fputc('\n', s_log); fflush(s_log);
}

// ── helpers ────────────────────────────────────────────────────────────────────
static const char* state_name(OverlayState s)
{
    switch (s) {
    case OverlayState::Searching:  return "Searching";
    case OverlayState::Attached:   return "Attached";
    case OverlayState::Suspended:  return "Suspended";
    case OverlayState::Detached:   return "Detached";
    case OverlayState::GameExited: return "GameExited";
    default: return "Unknown";
    }
}

// ── OverlayStateMachine ────────────────────────────────────────────────────────
void OverlayStateMachine::init(HWND overlayHwnd, ResizeFn onResize)
{
    m_overlay   = overlayHwnd;
    m_resize_fn = onResize;
    m_state     = OverlayState::Searching;
    smlog("init overlay=0x%llX", (unsigned long long)(ULONG_PTR)overlayHwnd);
}

void OverlayStateMachine::shutdown()
{
    if (s_log) { fclose(s_log); s_log = nullptr; }
}

bool OverlayStateMachine::gameAlive() const
{
    return m_state == OverlayState::Attached ||
           m_state == OverlayState::Suspended;
}

// ── findGame ──────────────────────────────────────────────────────────────────
bool OverlayStateMachine::findGame()
{
    // 1. Find PID of crossfire.exe.
    DWORD pid = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{ sizeof(pe) };
        if (Process32FirstW(snap, &pe)) do {
            if (_wcsicmp(pe.szExeFile, SM_GAME_EXE) == 0) {
                pid = pe.th32ProcessID; break;
            }
        } while (Process32NextW(snap, &pe));
        CloseHandle(snap);
    }
    if (!pid) return false;

    // 2. Find window with class SM_GAME_CLASS owned by that PID.
    struct Ctx { DWORD pid; HWND found; LONG best_area; };
    Ctx c{ pid, nullptr, -1 };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = (Ctx*)lp;
        DWORD wpid = 0;
        GetWindowThreadProcessId(h, &wpid);
        if (wpid != c->pid) return TRUE;
        char cls[64]{};
        GetClassNameA(h, cls, sizeof(cls));
        if (strcmp(cls, SM_GAME_CLASS) != 0) return TRUE;
        // Pick the one with largest window area (handles multiple windows of same class).
        RECT wr{};
        GetWindowRect(h, &wr);
        LONG area = (wr.right - wr.left) * (wr.bottom - wr.top);
        if (area > c->best_area) { c->best_area = area; c->found = h; }
        return TRUE;
    }, (LPARAM)&c);

    if (!c.found) {
        smlog("pid=%lu found but no '%s' window", pid, SM_GAME_CLASS);
        return false;
    }
    m_pid       = pid;
    m_game_hwnd = c.found;
    return true;
}

// ── checkAlive ────────────────────────────────────────────────────────────────
void OverlayStateMachine::setHandleMode(HandleMode mode)
{
    InterlockedExchange(&m_handle_mode, (LONG)mode);
}

DWORD OverlayStateMachine::targetHandleRights() const
{
    const HandleMode mode = (HandleMode)InterlockedCompareExchange(&m_handle_mode, 0, 0);
    return features_handle_mode_rights(mode);
}

bool OverlayStateMachine::checkAlive() const
{
    if (!m_pid || !m_game_hwnd) return false;
    if (!IsWindow(m_game_hwnd)) return false;
    DWORD wpid = 0;
    GetWindowThreadProcessId(m_game_hwnd, &wpid);
    if (wpid != m_pid) return false;
    return true;
}

// ── updateGeom ────────────────────────────────────────────────────────────────
void OverlayStateMachine::updateGeom()
{
    if (!m_game_hwnd || !IsWindow(m_game_hwnd)) return;

    OverlayGeom g;
    bool iconic = IsIconic(m_game_hwnd);

    if (iconic || !IsWindowVisible(m_game_hwnd)) {
        // Keep last valid geom; use full screen if we never had one.
        if (m_prev_geom.w > 0 && m_prev_geom.h > 0) {
            g = m_prev_geom;
        } else {
            g.x = 0; g.y = 0;
            g.w = (UINT)GetSystemMetrics(SM_CXSCREEN);
            g.h = (UINT)GetSystemMetrics(SM_CYSCREEN);
        }
    } else {
        // Use client rect (accurate for borderless; falls back to window rect if 0).
        RECT cr{};
        GetClientRect(m_game_hwnd, &cr);
        LONG cw = cr.right - cr.left, ch = cr.bottom - cr.top;
        if (cw > 0 && ch > 0) {
            POINT pt{ cr.left, cr.top };
            ClientToScreen(m_game_hwnd, &pt);
            g.x = pt.x; g.y = pt.y;
            g.w = (UINT)cw; g.h = (UINT)ch;
        } else {
            // GetWindowRect works even when the window has no client area.
            RECT wr{};
            GetWindowRect(m_game_hwnd, &wr);
            g.x = wr.left; g.y = wr.top;
            g.w = (UINT)(wr.right  - wr.left);
            g.h = (UINT)(wr.bottom - wr.top);
        }
        if (g.w > 0 && g.h > 0) m_prev_geom = g;
    }

    bool moved   = (g.x != m_geom.x || g.y != m_geom.y);
    bool resized = (g.w != m_geom.w || g.h != m_geom.h);
    m_geom = g;

    if ((moved || resized) && g.w > 0 && g.h > 0) {
        BOOL ok = SetWindowPos(m_overlay, nullptr,
                               g.x, g.y, (int)g.w, (int)g.h,
                               SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);
        if (!ok) smlog("SetWindowPos move/resize failed err=%lu", GetLastError());
        if (resized && m_resize_fn) m_resize_fn(g.w, g.h);
    }
}

// ── transitionTo ──────────────────────────────────────────────────────────────
void OverlayStateMachine::transitionTo(OverlayState next, const char* reason)
{
    if (m_state == next) return;
    smlog("state %s → %s (%s)  pid=%lu hwnd=0x%llX geom=[%d,%d %ux%u]",
          state_name(m_state), state_name(next), reason,
          (unsigned long)m_pid,
          (unsigned long long)(ULONG_PTR)m_game_hwnd,
          m_geom.x, m_geom.y, m_geom.w, m_geom.h);
    m_state = next;
}

// ── update ────────────────────────────────────────────────────────────────────
void OverlayStateMachine::update()
{
    const ULONGLONG now = GetTickCount64();

    switch (m_state) {
    // ── Searching / Detached: poll every SM_POLL_MS ──────────────────────────
    case OverlayState::Searching:
    case OverlayState::Detached:
        if (now - m_tick_poll < SM_POLL_MS) break;
        m_tick_poll = now;
        if (findGame() && checkAlive()) {
            ++m_pass;
            if (m_pass >= SM_PASS_THRESHOLD) {
                m_pass = 0; m_fail = 0;
                transitionTo(OverlayState::Attached, "game found");
                updateGeom();
            }
        } else {
            m_pass = 0;
            if (m_state != OverlayState::GameExited) {
                // If PID search returned nothing AND we were Attached before, → GameExited.
                // If we were Searching, stay Searching.
            }
        }
        break;

    // ── Attached ─────────────────────────────────────────────────────────────
    case OverlayState::Attached: {
        // Check alive less frequently than every frame.
        bool alive = true;
        if (now - m_tick_alive >= SM_ALIVE_MS) {
            m_tick_alive = now;
            alive = checkAlive();
        }

        if (!alive) {
            ++m_fail;
            if (m_fail >= SM_FAIL_THRESHOLD) {
                m_pid = 0; m_game_hwnd = nullptr;
                transitionTo(OverlayState::GameExited, "process gone");
                m_fail = 0;
            }
        } else {
            m_fail = 0;
            if (IsIconic(m_game_hwnd)) {
                // CrossFire keeps its window iconic even in fullscreen exclusive mode.
                // If the game process is STILL the foreground process, the user is in the
                // game — stay Attached and render at screen dimensions.
                HWND fg = GetForegroundWindow();
                DWORD fgpid = 0;
                if (fg) GetWindowThreadProcessId(fg, &fgpid);
                if (fgpid != m_pid) {
                    transitionTo(OverlayState::Suspended, "game minimized");
                }
                // Iconic but foreground = fullscreen exclusive; updateGeom uses screen dims.
            }
            updateGeom();
        }

        break;
    }

    // ── Suspended ─────────────────────────────────────────────────────────────
    case OverlayState::Suspended: {
        bool alive = true;
        if (now - m_tick_alive >= SM_ALIVE_MS) {
            m_tick_alive = now;
            alive = checkAlive();
        }

        if (!alive) {
            ++m_fail;
            if (m_fail >= SM_FAIL_THRESHOLD) {
                m_pid = 0; m_game_hwnd = nullptr;
                transitionTo(OverlayState::GameExited, "process gone while suspended");
                m_fail = 0;
            }
        } else {
            m_fail = 0;
            HWND fg = GetForegroundWindow();
            DWORD fgpid = 0;
            if (fg) GetWindowThreadProcessId(fg, &fgpid);
            if (!IsIconic(m_game_hwnd) || fgpid == m_pid) {
                transitionTo(OverlayState::Attached, "game restored / foreground");
                m_geom = {}; // force resize+reposition on restore
                updateGeom();
            }
        }

        break;
    }

    // ── GameExited: poll for new instance ─────────────────────────────────────
    case OverlayState::GameExited:
        if (now - m_tick_poll < SM_POLL_MS) break;
        m_tick_poll = now;
        m_pid = 0; m_game_hwnd = nullptr;
        if (findGame() && checkAlive()) {
            ++m_pass;
            if (m_pass >= SM_PASS_THRESHOLD) {
                m_pass = 0; m_fail = 0;
                transitionTo(OverlayState::Attached, "new game instance");
                updateGeom();
            }
        } else {
            m_pass = 0;
        }
        break;
    }
}
