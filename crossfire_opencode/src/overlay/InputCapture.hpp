#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "imgui.h"

// ── CaptureFlags ─────────────────────────────────────────────────────────────
// Kept only so existing call sites compile.  The capture path is now pure
// polling: no window styles, no capture, no clip, no focus changes, and no
// window subclassing.  Every flag below is inert.
struct CaptureFlags {
    bool no_rawinput    = false;
    bool no_style       = false;
    bool no_capture     = true;
    bool no_clip        = true;
    bool no_foreground  = true;
    bool no_showcursor  = true;
    bool allow_foreground = false;
};

// ── InputCapture ─────────────────────────────────────────────────────────────
// Menu input is polled, never received: GetAsyncKeyState for buttons/keys and
// GetCursorPos + ScreenToClient for the cursor.  The foreign Discord window is
// never modified, so its overlay never stalls.  Consequence: while the menu is
// open the game also sees the clicks; that is accepted and logged once.
//
// Wheel deltas are the only thing that cannot be polled, so they are collected
// from WM_INPUT delivered to our own hidden input window (RIDEV_INPUTSINK).
class InputCapture {
public:
    void setFlags(const CaptureFlags& f) { m_flags = f; }

    // Open menu.  overlayHwnd is the window whose client space the menu uses.
    void beginCapture(HWND overlayHwnd, HWND gameHwnd);
    // Discord path: surfaceHwnd is the window the menu is drawn into and whose
    // client space maps the cursor; inputSinkHwnd is our own hidden window that
    // receives wheel WM_INPUT.  No style or focus change is ever made.
    bool beginPassiveInput(HWND surfaceHwnd, HWND inputSinkHwnd,
                           HWND gameHwnd, UINT width, UINT height);

    // Close menu: stop polling and drop accumulated wheel deltas.
    void endCapture(HWND gameHwnd);

    // Every frame: track the surface size and clamp the polled cursor.
    void perFrame(HWND overlayHwnd, UINT width = 0, UINT height = 0);

    // WndProc (our own hidden window only): accumulate wheel deltas.
    void onWmInput(LPARAM lParam);

    // Legacy no-op: the real cursor is never hidden.
    bool onWmSetCursor() { return false; }

    // Poll the OS and queue ImGui input events.  Call after the platform
    // backend's NewFrame() and before ImGui::NewFrame() so these events are
    // the last ones applied.
    void feedImGui();

    // Draw software arrow at m_cursor — call after NewFrame(), before Render().
    void drawCursor(ImDrawList* dl);

    bool    active()    const { return m_active; }
    ImVec2  cursorPos() const { return m_cursor; }

private:
    bool           m_active      = false;
    HWND           m_coord       = nullptr; // menu coordinate space
    HWND           m_game        = nullptr;
    ImVec2         m_cursor      = {};
    float          m_w           = 1920.0f;
    float          m_h           = 1080.0f;
    float          m_wheel_y     = 0.0f;
    float          m_wheel_x     = 0.0f;
    bool           m_mouse_down[5] = {};
    bool           m_key_down[256] = {};
    CaptureFlags   m_flags       = {};
};

InputCapture& get_input_capture();
