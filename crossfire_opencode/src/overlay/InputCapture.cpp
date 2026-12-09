// InputCapture — pure polling input for the menu.
//
// Nothing about the host window is touched: no SetWindowLongPtr, no capture,
// no ClipCursor, no focus change, no WndProc subclass.  Buttons, keys and the
// cursor are read with GetAsyncKeyState/GetCursorPos and queued straight into
// ImGui's event API.  The only thing polling cannot provide is the wheel, so
// WM_INPUT (RIDEV_INPUTSINK) on our own hidden window accumulates deltas.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include "InputCapture.hpp"
#include "imgui.h"

// ── log ───────────────────────────────────────────────────────────────────────
static FILE* s_ic_log = nullptr;
static void iclog(const char* fmt, ...)
{
    if (!s_ic_log) s_ic_log = fopen("audiosvc_diag.log", "ab");
    if (!s_ic_log) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(s_ic_log, "[%02d:%02d:%02d] [IC] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap; va_start(ap, fmt); vfprintf(s_ic_log, fmt, ap); va_end(ap);
    fputc('\n', s_ic_log); fflush(s_ic_log);
}

// ── singleton ─────────────────────────────────────────────────────────────────
static InputCapture s_capture_instance;
InputCapture& get_input_capture() { return s_capture_instance; }

// ── raw input helpers (wheel only) ────────────────────────────────────────────
static bool register_raw_mouse(HWND hwnd, bool remove, bool input_sink = true)
{
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;
    rid.usUsage     = 0x02; // mouse
    DWORD active_flags = input_sink ? (RIDEV_INPUTSINK | RIDEV_DEVNOTIFY) : RIDEV_DEVNOTIFY;
    rid.dwFlags     = remove ? RIDEV_REMOVE : active_flags;
    rid.hwndTarget  = remove ? nullptr : hwnd;
    BOOL ok = RegisterRawInputDevices(&rid, 1, sizeof(rid));
    iclog("RegisterRawInputDevices(remove=%d) -> %s err=%lu", (int)remove,
          ok ? "OK" : "FAIL", (unsigned long)GetLastError());
    return ok == TRUE;
}

// ── VK → ImGuiKey ─────────────────────────────────────────────────────────────
struct KeyMap { int vk; ImGuiKey key; };

static const KeyMap kKeyMap[] = {
    { VK_BACK,      ImGuiKey_Backspace },  { VK_TAB,       ImGuiKey_Tab },
    { VK_RETURN,    ImGuiKey_Enter },      { VK_PAUSE,     ImGuiKey_Pause },
    { VK_CAPITAL,   ImGuiKey_CapsLock },   { VK_ESCAPE,    ImGuiKey_Escape },
    { VK_SPACE,     ImGuiKey_Space },      { VK_PRIOR,     ImGuiKey_PageUp },
    { VK_NEXT,      ImGuiKey_PageDown },   { VK_END,       ImGuiKey_End },
    { VK_HOME,      ImGuiKey_Home },       { VK_LEFT,      ImGuiKey_LeftArrow },
    { VK_UP,        ImGuiKey_UpArrow },    { VK_RIGHT,     ImGuiKey_RightArrow },
    { VK_DOWN,      ImGuiKey_DownArrow },  { VK_SNAPSHOT,  ImGuiKey_PrintScreen },
    { VK_INSERT,    ImGuiKey_Insert },     { VK_DELETE,    ImGuiKey_Delete },
    { VK_LWIN,      ImGuiKey_LeftSuper },  { VK_RWIN,      ImGuiKey_RightSuper },
    { VK_APPS,      ImGuiKey_Menu },       { VK_NUMLOCK,   ImGuiKey_NumLock },
    { VK_SCROLL,    ImGuiKey_ScrollLock },
    { VK_MULTIPLY,  ImGuiKey_KeypadMultiply },
    { VK_ADD,       ImGuiKey_KeypadAdd },
    { VK_SUBTRACT,  ImGuiKey_KeypadSubtract },
    { VK_DECIMAL,   ImGuiKey_KeypadDecimal },
    { VK_DIVIDE,    ImGuiKey_KeypadDivide },
    { VK_LSHIFT,    ImGuiKey_LeftShift },  { VK_RSHIFT,    ImGuiKey_RightShift },
    { VK_LCONTROL,  ImGuiKey_LeftCtrl },   { VK_RCONTROL,  ImGuiKey_RightCtrl },
    { VK_LMENU,     ImGuiKey_LeftAlt },    { VK_RMENU,     ImGuiKey_RightAlt },
    { VK_OEM_1,     ImGuiKey_Semicolon },  { VK_OEM_PLUS,  ImGuiKey_Equal },
    { VK_OEM_COMMA, ImGuiKey_Comma },      { VK_OEM_MINUS, ImGuiKey_Minus },
    { VK_OEM_PERIOD,ImGuiKey_Period },     { VK_OEM_2,     ImGuiKey_Slash },
    { VK_OEM_3,     ImGuiKey_GraveAccent },{ VK_OEM_4,     ImGuiKey_LeftBracket },
    { VK_OEM_5,     ImGuiKey_Backslash },  { VK_OEM_6,     ImGuiKey_RightBracket },
    { VK_OEM_7,     ImGuiKey_Apostrophe },
    // Digits
    { '0', ImGuiKey_0 }, { '1', ImGuiKey_1 }, { '2', ImGuiKey_2 },
    { '3', ImGuiKey_3 }, { '4', ImGuiKey_4 }, { '5', ImGuiKey_5 },
    { '6', ImGuiKey_6 }, { '7', ImGuiKey_7 }, { '8', ImGuiKey_8 },
    { '9', ImGuiKey_9 },
    // Keypad digits
    { VK_NUMPAD0, ImGuiKey_Keypad0 }, { VK_NUMPAD1, ImGuiKey_Keypad1 },
    { VK_NUMPAD2, ImGuiKey_Keypad2 }, { VK_NUMPAD3, ImGuiKey_Keypad3 },
    { VK_NUMPAD4, ImGuiKey_Keypad4 }, { VK_NUMPAD5, ImGuiKey_Keypad5 },
    { VK_NUMPAD6, ImGuiKey_Keypad6 }, { VK_NUMPAD7, ImGuiKey_Keypad7 },
    { VK_NUMPAD8, ImGuiKey_Keypad8 }, { VK_NUMPAD9, ImGuiKey_Keypad9 },
    // Letters
    { 'A', ImGuiKey_A }, { 'B', ImGuiKey_B }, { 'C', ImGuiKey_C },
    { 'D', ImGuiKey_D }, { 'E', ImGuiKey_E }, { 'F', ImGuiKey_F },
    { 'G', ImGuiKey_G }, { 'H', ImGuiKey_H }, { 'I', ImGuiKey_I },
    { 'J', ImGuiKey_J }, { 'K', ImGuiKey_K }, { 'L', ImGuiKey_L },
    { 'M', ImGuiKey_M }, { 'N', ImGuiKey_N }, { 'O', ImGuiKey_O },
    { 'P', ImGuiKey_P }, { 'Q', ImGuiKey_Q }, { 'R', ImGuiKey_R },
    { 'S', ImGuiKey_S }, { 'T', ImGuiKey_T }, { 'U', ImGuiKey_U },
    { 'V', ImGuiKey_V }, { 'W', ImGuiKey_W }, { 'X', ImGuiKey_X },
    { 'Y', ImGuiKey_Y }, { 'Z', ImGuiKey_Z },
    // Function keys
    { VK_F1,  ImGuiKey_F1 },  { VK_F2,  ImGuiKey_F2 },  { VK_F3,  ImGuiKey_F3 },
    { VK_F4,  ImGuiKey_F4 },  { VK_F5,  ImGuiKey_F5 },  { VK_F6,  ImGuiKey_F6 },
    { VK_F7,  ImGuiKey_F7 },  { VK_F8,  ImGuiKey_F8 },  { VK_F9,  ImGuiKey_F9 },
    { VK_F10, ImGuiKey_F10 }, { VK_F11, ImGuiKey_F11 }, { VK_F12, ImGuiKey_F12 },
};

static const int kMouseVk[5] = {
    VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2
};

// ── beginCapture ──────────────────────────────────────────────────────────────
void InputCapture::beginCapture(HWND overlayHwnd, HWND gameHwnd)
{
    if (m_active) return;
    m_coord  = overlayHwnd ? overlayHwnd : gameHwnd;
    m_game   = gameHwnd;
    m_active = true;

    // Raw input is only needed for the wheel; it is registered on the window we
    // already own and never alters it.
    /* RIDEV_INPUTSINK obrigatório: janela tem WS_EX_NOACTIVATE e nunca vira foreground */
    if (!m_flags.no_rawinput) register_raw_mouse(overlayHwnd, false, true);

    POINT pt{};
    if (GetCursorPos(&pt) && m_coord && IsWindow(m_coord))
        ScreenToClient(m_coord, &pt);
    m_cursor.x = max(0.0f, min((float)pt.x, m_w - 1.0f));
    m_cursor.y = max(0.0f, min((float)pt.y, m_h - 1.0f));
    iclog("beginCapture (polling only) coord=0x%llX cursor=(%.0f,%.0f)",
          (unsigned long long)(ULONG_PTR)m_coord, m_cursor.x, m_cursor.y);
}

bool InputCapture::beginPassiveInput(HWND surfaceHwnd, HWND inputSinkHwnd,
                                     HWND gameHwnd, UINT width, UINT height)
{
    if (m_active) return true;

    // surfaceHwnd is the Discord overlay window: its client area is exactly the
    // game client rect, so ScreenToClient on it yields menu coordinates.  The
    // hidden inputSinkHwnd only receives wheel WM_INPUT.
    m_coord  = surfaceHwnd ? surfaceHwnd : gameHwnd;
    m_game   = gameHwnd;
    m_active = true;
    m_w = (float)(width ? width : 1);
    m_h = (float)(height ? height : 1);
    m_wheel_x = m_wheel_y = 0.0f;

    if (!m_flags.no_rawinput) {
        if (!register_raw_mouse(inputSinkHwnd, false))
            iclog("wheel WM_INPUT registration failed; wheel disabled");
    }

    POINT pt{};
    if (GetCursorPos(&pt) && m_coord && IsWindow(m_coord))
        ScreenToClient(m_coord, &pt);
    m_cursor.x = max(0.0f, min((float)pt.x, m_w - 1.0f));
    m_cursor.y = max(0.0f, min((float)pt.y, m_h - 1.0f));
    iclog("passive polling active: coord=0x%llX size=%ux%u cursor=(%.0f,%.0f)",
          (unsigned long long)(ULONG_PTR)m_coord, width, height,
          m_cursor.x, m_cursor.y);
    return true;
}

// ── endCapture ────────────────────────────────────────────────────────────────
void InputCapture::endCapture(HWND /*gameHwnd*/)
{
    if (!m_active) return;

    if (!m_flags.no_rawinput) register_raw_mouse(nullptr, true);

    m_active  = false;
    m_coord   = nullptr;
    m_game    = nullptr;
    m_wheel_x = m_wheel_y = 0.0f;
    for (int i = 0; i < 5; ++i)   m_mouse_down[i] = false;
    for (int i = 0; i < 256; ++i) m_key_down[i]   = false;
    iclog("endCapture done");
}

// ── perFrame ──────────────────────────────────────────────────────────────────
void InputCapture::perFrame(HWND /*overlayHwnd*/, UINT width, UINT height)
{
    if (!m_active) return;
    if (width && height) {
        m_w = (float)width;
        m_h = (float)height;
    }
    m_cursor.x = max(0.0f, min(m_cursor.x, m_w - 1.0f));
    m_cursor.y = max(0.0f, min(m_cursor.y, m_h - 1.0f));
}

// ── feedImGui ─────────────────────────────────────────────────────────────────
void InputCapture::feedImGui()
{
    if (!m_active) return;
    ImGuiIO& io = ImGui::GetIO();

    // Cursor: absolute screen position mapped into the surface client space.
    POINT pt{};
    if (GetCursorPos(&pt)) {
        if (m_coord && IsWindow(m_coord)) ScreenToClient(m_coord, &pt);
        m_cursor.x = max(0.0f, min((float)pt.x, m_w - 1.0f));
        m_cursor.y = max(0.0f, min((float)pt.y, m_h - 1.0f));
        io.AddMousePosEvent(m_cursor.x, m_cursor.y);
    }

    // Buttons: global state, edge detected.
    for (int i = 0; i < 5; ++i) {
        const bool down = (GetAsyncKeyState(kMouseVk[i]) & 0x8000) != 0;
        if (down != m_mouse_down[i]) {
            m_mouse_down[i] = down;
            io.AddMouseButtonEvent(i, down);
        }
    }

    // Wheel: accumulated from WM_INPUT on our own hidden window.
    if (m_wheel_y != 0.0f) { io.AddMouseWheelEvent(0.0f, m_wheel_y); m_wheel_y = 0.0f; }
    if (m_wheel_x != 0.0f) { io.AddMouseWheelEvent(m_wheel_x, 0.0f); m_wheel_x = 0.0f; }

    // Keyboard: global state, edge detected.
    const int n = (int)(sizeof(kKeyMap) / sizeof(kKeyMap[0]));
    for (int i = 0; i < n; ++i) {
        const int vk = kKeyMap[i].vk;
        const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (down != m_key_down[vk]) {
            m_key_down[vk] = down;
            io.AddKeyEvent(kKeyMap[i].key, down);
        }
    }

    // Modifiers: submitted every poll so ImGui never sees a stale modifier.
    io.AddKeyEvent(ImGuiMod_Ctrl,  (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0);
    io.AddKeyEvent(ImGuiMod_Shift, (GetAsyncKeyState(VK_SHIFT)   & 0x8000) != 0);
    io.AddKeyEvent(ImGuiMod_Alt,   (GetAsyncKeyState(VK_MENU)    & 0x8000) != 0);
    io.AddKeyEvent(ImGuiMod_Super,
                   (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
                   (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);

    io.MouseDrawCursor = false;
}

// ── onWmInput ─────────────────────────────────────────────────────────────────
void InputCapture::onWmInput(LPARAM lParam)
{
    if (!m_active) return;

    UINT size = sizeof(RAWINPUT);
    RAWINPUT ri{};
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam),
                        RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) == (UINT)-1)
        return;
    if (ri.header.dwType != RIM_TYPEMOUSE) return;

    const RAWMOUSE& m = ri.data.mouse;
    if (m.usButtonFlags & RI_MOUSE_WHEEL)
        m_wheel_y += (float)(SHORT)m.usButtonData / (float)WHEEL_DELTA;
    if (m.usButtonFlags & RI_MOUSE_HWHEEL)
        m_wheel_x -= (float)(SHORT)m.usButtonData / (float)WHEEL_DELTA;
}

// ── drawCursor ────────────────────────────────────────────────────────────────
void InputCapture::drawCursor(ImDrawList* dl)
{
    if (!m_active || !dl) return;
    const float x = m_cursor.x, y = m_cursor.y;
    dl->AddTriangleFilled(ImVec2(x, y), ImVec2(x, y + 15.0f),
                          ImVec2(x + 10.0f, y + 10.0f), IM_COL32(255, 255, 255, 230));
    dl->AddLine(ImVec2(x, y), ImVec2(x, y + 15.0f),          IM_COL32(0, 0, 0, 200));
    dl->AddLine(ImVec2(x, y + 15.0f), ImVec2(x + 10.0f, y + 10.0f), IM_COL32(0, 0, 0, 200));
    dl->AddLine(ImVec2(x + 10.0f, y + 10.0f), ImVec2(x, y), IM_COL32(0, 0, 0, 200));
    dl->AddTriangleFilled(ImVec2(x + 1.5f, y + 2.0f), ImVec2(x + 1.5f, y + 12.5f),
                          ImVec2(x + 8.5f, y + 9.0f), IM_COL32(50, 50, 180, 180));
}
