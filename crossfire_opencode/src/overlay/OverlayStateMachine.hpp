#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../features.h"

// ── constants ────────────────────────────────────────────────────────────────
static constexpr DWORD   SM_POLL_MS             = 500;   // Searching/Detached poll interval
static constexpr int     SM_FAIL_THRESHOLD      = 3;     // consecutive fails → Detached
static constexpr int     SM_PASS_THRESHOLD      = 2;     // consecutive passes → Attached
static constexpr DWORD   SM_ALIVE_MS            = 500;   // process alive check interval
static constexpr wchar_t SM_GAME_EXE[]          = L"crossfire.exe";
static constexpr char    SM_GAME_CLASS[]        = "CrossFire";

enum class OverlayState { Searching, Attached, Suspended, Detached, GameExited };

// Overlay geometry in screen coordinates.
struct OverlayGeom { int x = 0, y = 0; UINT w = 0, h = 0; };

class OverlayStateMachine {
public:
    // Called once after the overlay window is created.
    // onResize is called when the overlay must resize its swapchain (non-null only needed
    // for OwnWindowSurface; pass nullptr for Discord surface which manages its own size).
    using ResizeFn = void(*)(UINT w, UINT h);
    void  init(HWND overlayHwnd, ResizeFn onResize);
    void  shutdown();
    void  setHandleMode(HandleMode mode);
    DWORD targetHandleRights() const;

    // Call every render tick (or every 8ms idle tick).
    void  update();

    // ── queries ──────────────────────────────────────────────────────────────
    OverlayState  state()         const { return m_state; }
    // True only in Attached (game visible, overlay over it).
    bool          shouldRender()  const { return m_state == OverlayState::Attached; }
    // True in Attached or Suspended (game alive, don't skip resize/z-order logic).
    bool          gameAlive()     const;
    HWND          gameHwnd()      const { return m_game_hwnd; }
    DWORD         gamePid()       const { return m_pid; }
    OverlayGeom   geom()          const { return m_geom; }
    UINT          w()             const { return m_geom.w; }
    UINT          h()             const { return m_geom.h; }

private:
    // ── internals ────────────────────────────────────────────────────────────
    bool  findGame();         // enumerate processes + windows; sets m_pid + m_game_hwnd
    bool  checkAlive() const; // validate HWND and its current owner PID
    void  updateGeom();       // read rect and resize only; never changes z-order
    void  transitionTo(OverlayState next, const char* reason);

    // ── state ────────────────────────────────────────────────────────────────
    HWND          m_overlay    = nullptr;
    HWND          m_game_hwnd  = nullptr;
    DWORD         m_pid        = 0;
    OverlayState  m_state      = OverlayState::Searching;
    OverlayGeom   m_geom;        // current applied geom
    OverlayGeom   m_prev_geom;   // last valid geom (kept across minimize)
    ResizeFn      m_resize_fn  = nullptr;
    mutable volatile LONG m_handle_mode = (LONG)HandleMode::None;

    int      m_fail     = 0;
    int      m_pass     = 0;
    ULONGLONG m_tick_poll   = 0;
    ULONGLONG m_tick_alive  = 0;
};
