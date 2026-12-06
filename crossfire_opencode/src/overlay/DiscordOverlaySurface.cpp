// DiscordOverlaySurface — render into the Discord overlay window that is
// already positioned over the game client.
//
// Discord's visible "Discord Overlay" HWND sits on top of CrossFire. Only that
// window (and its own CEF descendants) is a valid target; ordinary Discord UI
// windows are deliberately rejected. This surface therefore tries, in order:
//
//   Rung 1  DX11 + DirectComposition on the matched Discord HWND
//   Rung 2  DX11 + DirectComposition on the CEF child (Chrome_RenderWidgetHostHWND)
//   Rung 3  D3D9Ex on the matched Discord HWND
//
// Nothing here exits the process.  A missing Discord window is a normal state:
// startup retries until the real overlay appears, and a lost target is
// re-acquired every 250 ms.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <tlhelp32.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include "IOverlaySurface.hpp"
#include "InputCapture.hpp"
#include "../menu.h"
#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_dx9.h"
#include "../drv.h"

// ---------------------------------------------------------------- logging ----
static FILE* s_log = nullptr;

static void dlog(const char* fmt, ...)
{
    if (!s_log) s_log = fopen("audiosvc_diag.log", "ab");
    if (!s_log) return;
    fseek(s_log, 0, SEEK_END);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(s_log, "[%02d:%02d:%02d] [Discord] ",
            st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(s_log, fmt, ap);
    va_end(ap);
    fputc('\n', s_log);
    fflush(s_log);
}

static void hresult_log(const char* what, HRESULT hr)
{
    dlog("%s failed hr=0x%08lX", what, (unsigned long)hr);
}

// --------------------------------------------------------------- helpers -----
template <class T> static void safe_rel(T*& p)
{
    if (p) { p->Release(); p = nullptr; }
}

static const char* base_name(const char* path)
{
    const char* slash = strrchr(path, '\\');
    return slash ? slash + 1 : path;
}

static bool rect_nonzero(const RECT& r)
{
    return (r.right - r.left) > 0 && (r.bottom - r.top) > 0;
}

static bool rect_intersects(const RECT& a, const RECT& b)
{
    RECT o{};
    return IntersectRect(&o, &a, &b) != FALSE && rect_nonzero(o);
}

static bool class_is(HWND h, const char* want)
{
    char cls[128]{};
    GetClassNameA(h, cls, sizeof(cls));
    return strcmp(cls, want) == 0;
}

static void window_text(HWND h, char* out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = 0;
    GetWindowTextA(h, out, (int)cap);
}

// ------------------------------------------------------- process discovery ---
struct PidList { DWORD pid[16]; int n = 0; };

static PidList discord_pids()
{
    PidList out{};
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"Discord.exe") == 0 && out.n < 16)
                out.pid[out.n++] = pe.th32ProcessID;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

static bool pid_in(const PidList& list, DWORD pid)
{
    for (int i = 0; i < list.n; ++i)
        if (list.pid[i] == pid) return true;
    return false;
}

static DWORD find_process(const wchar_t* exe)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exe) == 0) { pid = pe.th32ProcessID; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

struct FindGameCtx { DWORD pid; HWND hwnd; };

static BOOL CALLBACK find_game_cb(HWND h, LPARAM lp)
{
    auto* c = reinterpret_cast<FindGameCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || !IsWindowVisible(h)) return TRUE;

    char cls[64]{};
    GetClassNameA(h, cls, sizeof(cls));
    if (strcmp(cls, "CrossFire") == 0 || strcmp(cls, "CrossFireMainWnd") == 0) {
        c->hwnd = h;
        return FALSE;
    }
    if (!c->hwnd) c->hwnd = h; // first visible window is a usable fallback
    return TRUE;
}

static HWND find_game_window()
{
    const DWORD pid = find_process(L"crossfire.exe");
    if (!pid) return nullptr;
    FindGameCtx c{ pid, nullptr };
    EnumWindows(find_game_cb, reinterpret_cast<LPARAM>(&c));
    return c.hwnd;
}

static bool game_client_screen(HWND game, RECT* out)
{
    if (!game || !IsWindow(game) || !out) return false;
    RECT cr{};
    if (!GetClientRect(game, &cr) || !rect_nonzero(cr)) return false;
    POINT origin{ 0, 0 };
    if (!ClientToScreen(game, &origin)) return false;
    out->left   = origin.x;
    out->top    = origin.y;
    out->right  = origin.x + (cr.right - cr.left);
    out->bottom = origin.y + (cr.bottom - cr.top);
    return true;
}

// ------------------------------------------------------- window candidates ---
struct WindowInfo {
    HWND    hwnd = nullptr;
    DWORD   pid = 0;
    RECT    rect{};
    LONG_PTR ex = 0;
    bool    visible = false;
    bool    is_cef = false;
    char    cls[64]{};
    char    title[128]{};
};

struct EnumCtx {
    const PidList* pids = nullptr;
    RECT game{};
    bool have_game = false;
    WindowInfo tops[64];
    int ntop = 0;
    WindowInfo cefs[64];
    int ncef = 0;
};

static void record_window(EnumCtx* ctx, HWND h, bool child)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid_in(*ctx->pids, pid)) return;

    RECT wr{};
    if (!GetWindowRect(h, &wr) || !rect_nonzero(wr)) return;
    if (ctx->have_game && !rect_intersects(wr, ctx->game)) return;

    WindowInfo w{};
    w.hwnd = h;
    w.pid = pid;
    w.rect = wr;
    w.ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    w.visible = IsWindowVisible(h) != FALSE;
    window_text(h, w.title, sizeof(w.title));
    GetClassNameA(h, w.cls, sizeof(w.cls));
    w.is_cef = strcmp(w.cls, "Chrome_RenderWidgetHostHWND") == 0;

    if (child) {
        if (ctx->ncef < 64) ctx->cefs[ctx->ncef++] = w;
    } else {
        if (ctx->ntop < 64) ctx->tops[ctx->ntop++] = w;
    }
}

static BOOL CALLBACK enum_child_cb(HWND h, LPARAM lp)
{
    record_window(reinterpret_cast<EnumCtx*>(lp), h, true);
    return TRUE;
}

static BOOL CALLBACK enum_top_cb(HWND h, LPARAM lp)
{
    auto* ctx = reinterpret_cast<EnumCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid_in(*ctx->pids, pid)) return TRUE;
    record_window(ctx, h, false);
    EnumChildWindows(h, enum_child_cb, lp);
    return TRUE;
}

// Never use an ordinary Discord app window as a fallback. The game overlay is
// specifically the visible Chrome_WidgetWin_1 titled "Discord Overlay".
static const WindowInfo* best_top(const EnumCtx& ctx)
{
    if (!ctx.have_game) return nullptr;
    for (int i = 0; i < ctx.ntop; ++i) {
        const WindowInfo& w = ctx.tops[i];
        if (w.visible &&
            strcmp(w.cls, "Chrome_WidgetWin_1") == 0 &&
            _stricmp(w.title, "Discord Overlay") == 0)
            return &ctx.tops[i];
    }
    return nullptr;
}

static const WindowInfo* best_cef(const EnumCtx& ctx)
{
    if (!ctx.have_game) return nullptr;
    const WindowInfo* overlay = best_top(ctx);
    if (!overlay) return nullptr;
    for (int i = 0; i < ctx.ncef; ++i) {
        const WindowInfo& w = ctx.cefs[i];
        if (w.is_cef && w.visible &&
            GetAncestor(w.hwnd, GA_ROOT) == overlay->hwnd)
            return &w;
    }
    return nullptr;
}

bool discord_overlay_available(HWND gameHwnd)
{
    HWND game = gameHwnd && IsWindow(gameHwnd)
        ? gameHwnd : find_game_window();
    EnumCtx ctx{};
    const PidList pids = discord_pids();
    if (!pids.n || !game_client_screen(game, &ctx.game)) return false;
    ctx.pids = &pids;
    ctx.have_game = true;
    EnumWindows(enum_top_cb, reinterpret_cast<LPARAM>(&ctx));
    return best_top(ctx) != nullptr;
}

static bool dir_exists(const char* d)
{
    const DWORD a = GetFileAttributesA(d);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static void split_dir(const char* p, char* out, size_t cap)
{
    const char* slash = strrchr(p, '\\');
    const size_t n = slash ? (size_t)(slash - p) : 0;
    if (n >= cap) { out[0] = 0; return; }
    memcpy(out, p, n);
    out[n] = 0;
}

static const char* doc_path()
{
    static char path[MAX_PATH]{};
    if (path[0]) return path;

    // Prefer an existing docs/ directory so the report lands in the repo
    // regardless of the process working directory.  Only create one when none
    // of the candidates already exists.
    const char* candidates[] = {
        "docs\\discord-windows.txt",
        "..\\docs\\discord-windows.txt",
        "..\\..\\docs\\discord-windows.txt",
        "..\\..\\..\\docs\\discord-windows.txt",
    };
    for (const char* c : candidates) {
        char dir[MAX_PATH]{};
        split_dir(c, dir, sizeof(dir));
        if (dir[0] && dir_exists(dir)) {
            snprintf(path, sizeof(path), "%s", c);
            return path;
        }
    }

    char dir[MAX_PATH]{};
    split_dir(candidates[0], dir, sizeof(dir));
    if (dir[0]) CreateDirectoryA(dir, nullptr);
    snprintf(path, sizeof(path), "%s", candidates[0]);
    return path;
}

static void write_windows_doc(const EnumCtx& ctx)
{
    const char* p = doc_path();
    FILE* f = fopen(p, "w");
    if (!f) { dlog("cannot write %s", p); return; }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(f, "# Discord window enumeration\n");
    fprintf(f, "# refreshed %04d-%02d-%02d %02d:%02d:%02d\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    if (ctx.have_game)
        fprintf(f, "# game client rect screen=(%ld,%ld)-(%ld,%ld)\n",
                ctx.game.left, ctx.game.top, ctx.game.right, ctx.game.bottom);
    else
        fprintf(f, "# game client rect: unknown (no CrossFire window)\n");
    fprintf(f, "#\n");
    fprintf(f, "# kind  hwnd               pid      visible exstyle      "
               "rect(screen)                  class / title\n");

    auto overlap = [&ctx](const RECT& r) -> const char* {
        if (!ctx.have_game) return "unknown";
        return rect_intersects(r, ctx.game) ? "yes" : "no";
    };

    for (int i = 0; i < ctx.ntop; ++i) {
        const WindowInfo& w = ctx.tops[i];
        fprintf(f, "top   0x%016llX %-8lu %-7d 0x%08llX (%ld,%ld)-(%ld,%ld) overlap=%-3s %s / %s\n",
                (unsigned long long)(ULONG_PTR)w.hwnd,
                (unsigned long)w.pid, w.visible ? 1 : 0,
                (unsigned long long)w.ex,
                w.rect.left, w.rect.top, w.rect.right, w.rect.bottom,
                overlap(w.rect), w.cls, w.title);
    }
    for (int i = 0; i < ctx.ncef; ++i) {
        const WindowInfo& w = ctx.cefs[i];
        fprintf(f, "child 0x%016llX %-8lu %-7d 0x%08llX (%ld,%ld)-(%ld,%ld) overlap=%-3s %s / %s\n",
                (unsigned long long)(ULONG_PTR)w.hwnd,
                (unsigned long)w.pid, w.visible ? 1 : 0,
                (unsigned long long)w.ex,
                w.rect.left, w.rect.top, w.rect.right, w.rect.bottom,
                overlap(w.rect), w.cls, w.title);
    }

    const WindowInfo* top = best_top(ctx);
    const WindowInfo* cef = best_cef(ctx);
    fprintf(f, "#\n");
    if (top)
        fprintf(f, "# accepted top-level: hwnd=0x%016llX class=%s title=%s\n",
                (unsigned long long)(ULONG_PTR)top->hwnd, top->cls, top->title);
    else
        fprintf(f, "# accepted top-level: none\n");
    if (cef)
        fprintf(f, "# accepted cef child: hwnd=0x%016llX class=%s title=%s\n",
                (unsigned long long)(ULONG_PTR)cef->hwnd, cef->cls, cef->title);
    else
        fprintf(f, "# accepted cef child: none\n");
    fclose(f);
}

static void log_discordhook(HWND game)
{
    DWORD pid = 0;
    if (game) GetWindowThreadProcessId(game, &pid);
    if (!pid) { dlog("DiscordHook64.dll: unknown (no game pid)"); return; }

    KDRV_MODULE mods[KDRV_MAX_MODULES]{};
    const int n = drv_modules(pid, mods, KDRV_MAX_MODULES);
    bool found = false;
    for (int i = 0; i < n; ++i) {
        if (strstr(mods[i].name, "DiscordHook")) { found = true; break; }
    }
    dlog("DiscordHook64.dll loaded in crossfire.exe: %s (modules=%d)",
         found ? "yes" : "no", n);
}

// The Discord window is never modified: no GWL_EXSTYLE writes, no persisted
// style backup, no WndProc subclass.  Menu input is polled (InputCapture), so
// the overlay can never stall on a style change.

// ---------------------------------------------------------- input window -----
static LRESULT CALLBACK input_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INPUT) {
        get_input_capture().onWmInput(lp);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// --------------------------------------------------------------- surface -----
class DiscordOverlaySurface final : public IOverlaySurface {
public:
    bool init(HWND gameHwnd) override
    {
        m_game = gameHwnd ? gameHwnd : find_game_window();
        if (!m_game) m_game = find_game_window();

        s_active = this;
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

        if (!create_input_window()) {
            dlog("failed to create hidden raw-input window");
            return false;
        }

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        menu_add_fonts();
        if (!ImGui_ImplWin32_Init(m_input)) {
            dlog("ImGui_ImplWin32_Init failed");
            shutdown();
            return false;
        }
        m_imgui_ready = true;

        // Log the hook state as soon as a game pid is known, even when no
        // Discord window is available yet.
        log_discordhook(m_game);

        // The overlay window is created lazily.  Wait briefly, then let
        // overlay.cpp take the emergency rung; never exit the process here.
        if (!acquire_targets()) {
            dlog("no Discord overlay window yet; waiting up to 5s");
            const ULONGLONG deadline = GetTickCount64() + 5000;
            while (GetTickCount64() < deadline) {
                Sleep(250);
                if (acquire_targets()) break;
            }
        }
        if (!m_target) {
            dlog("no Discord overlay window matched the game client rect");
            shutdown();
            return false;
        }

        if (!create_render()) {
            dlog("all Discord render rungs failed");
            shutdown();
            return false;
        }

        m_initialized = true;
        return true;
    }

    void shutdown() override
    {
        release_render();
        if (m_imgui_ready) {
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            m_imgui_ready = false;
        }
        if (m_input) { DestroyWindow(m_input); m_input = nullptr; }
        m_initialized = false;
        m_target = nullptr;
        if (s_active == this) s_active = nullptr;
    }

    HWND hwnd() override { return m_input; }
    ID3D11Device* d3d11_device() override { return m_dev; }

    bool beginFrame(FrameInfo& info) override
    {
        if (!m_initialized) return false;

        if (!m_target || !IsWindow(m_target)) {
            const ULONGLONG now = GetTickCount64();
            if (now - m_last_acquire >= 250) {
                m_last_acquire = now;
                if (acquire_targets()) {
                    dlog("Discord target reappeared; rebuilding render target");
                    release_render();
                    if (!create_render()) dlog("rebuild failed; waiting again");
                }
            }
            if (!m_target || !IsWindow(m_target)) return false;
        }

        if (!compute_geometry()) return false;

        static ULONGLONG s_last = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - s_last < 1000ULL / 240) { Sleep(1); return false; }
        s_last = now;

        info.w = m_w;
        info.h = m_h;
        info.vp_x = 0.0f;
        info.vp_y = 0.0f;
        return true;
    }

    void endFrame() override
    {
        if (m_rung == Rung::D3D9) {
            m_d9dev->Clear(0, nullptr, D3DCLEAR_TARGET,
                           D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0);
            m_d9dev->BeginScene();
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            m_d9dev->EndScene();

            // The backbuffer is game-client sized.  Present it 1:1 at the game
            // origin inside the Discord window instead of letting D3D9 stretch
            // it across the whole client area.  If the destination is rejected
            // (negative or out of range), fall back to a normal present.
            RECT dest{ m_vp_x, m_vp_y,
                       m_vp_x + (LONG)m_w, m_vp_y + (LONG)m_h };
            HRESULT phr = m_d9dev->Present(nullptr, &dest, nullptr, nullptr);
            if (FAILED(phr)) {
                static int n = 0;
                if (n++ < 5) dlog("D3D9 Present(dest) failed hr=0x%08lX", (unsigned long)phr);
                phr = m_d9dev->Present(nullptr, nullptr, nullptr, nullptr);
            }
            {
                static int shown = 0;
                if (shown < 3) { ++shown; dlog("D3D9 Present hr=0x%08lX w=%u h=%u vp=(%d,%d)",
                    (unsigned long)phr, m_w, m_h, m_vp_x, m_vp_y); }
            }
            return;
        }

        if (!m_ctx || !m_rtv) return;
        const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        m_ctx->OMSetRenderTargets(1, &m_rtv, nullptr);
        m_ctx->ClearRenderTargetView(m_rtv, clear);
        D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)m_w, (float)m_h, 0.0f, 1.0f };
        m_ctx->RSSetViewports(1, &vp);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        m_sc->Present(1, 0);
        if (m_dcomp) m_dcomp->Commit();
    }

    void imguiNewFrame() override
    {
        if (m_rung == Rung::D3D9) ImGui_ImplDX9_NewFrame();
        else                       ImGui_ImplDX11_NewFrame();
    }

    void setMenuOpen(bool open) override
    {
        m_menu_open = open;
        if (open) {
            // The Discord window is untouched: input is polled globally, so the
            // menu works while the game keeps focus.  Consequence: clicks also
            // reach the game while the menu is open.
            get_input_capture().beginPassiveInput(
                m_target, m_input, m_game, m_w ? m_w : 1, m_h ? m_h : 1);
            dlog("menu open: polling input only; Discord exstyle untouched, "
                 "clicks also reach the game");
        } else {
            get_input_capture().endCapture(m_game);
        }
    }

    void setMenuHitTest(bool /*inside*/) override {}
    void setMenuScreenRect(const RECT& /*r*/) override {}

    void setGameHwnd(HWND h) override
    {
        if (h && h != m_game) {
            m_game = h;
            dlog("game hwnd updated to 0x%llX",
                 (unsigned long long)(ULONG_PTR)h);
        }
    }

    bool alive() override { return m_initialized; }

    const char* name() const override
    {
        switch (m_rung) {
        case Rung::DCOMP_CHILD: return "discord/child";
        case Rung::DCOMP_TOP: return "discord/dcomp";
        case Rung::DCOMP_CEF: return "discord/cef";
        case Rung::D3D9:      return "discord/d3d9";
        default:              return "discord/none";
        }
    }

private:
    enum class Rung { NONE, DCOMP_CHILD, DCOMP_TOP, DCOMP_CEF, D3D9 };

    // ------------------------------------------------------- child window --
    // A plain child window we own, parented into Discord's overlay window.
    // WS_EX_TRANSPARENT keeps it out of hit-testing so clicks still reach the
    // game, and DirectComposition renders its content with per-pixel alpha.
    bool create_child_target(HWND parent)
    {
        destroy_child();

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"BrasaDiscordChild";
        if (!RegisterClassExW(&wc) &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;

        m_child = CreateWindowExW(
            WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            wc.lpszClassName, L"", WS_CHILD | WS_VISIBLE,
            0, 0, m_w ? m_w : 1, m_h ? m_h : 1,
            parent, nullptr, wc.hInstance, nullptr);
        if (!m_child) {
            dlog("CreateWindowExW(child) failed err=%lu",
                 (unsigned long)GetLastError());
            return false;
        }
        m_child_parent = parent;
        dlog("created child hwnd=0x%llX inside parent=0x%llX",
             (unsigned long long)(ULONG_PTR)m_child,
             (unsigned long long)(ULONG_PTR)parent);
        return true;
    }

    void destroy_child()
    {
        if (m_child) {
            DestroyWindow(m_child);
            m_child = nullptr;
            m_child_parent = nullptr;
        }
    }

    // ------------------------------------------------------- input window --
    bool create_input_window()
    {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = input_wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"BrasaDiscordInput";
        if (!RegisterClassExW(&wc) &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;

        m_input = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            wc.lpszClassName, L"", WS_POPUP,
            0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
        return m_input != nullptr;
    }

    // ---------------------------------------------------------- target ----
    bool acquire_targets()
    {
        if (!m_game || !IsWindow(m_game)) m_game = find_game_window();

        EnumCtx ctx{};
        const PidList pids = discord_pids();
        if (pids.n == 0) {
            dlog("Discord.exe is not running");
            return false;
        }
        ctx.pids = &pids;
        ctx.have_game = game_client_screen(m_game, &ctx.game);
        EnumWindows(enum_top_cb, reinterpret_cast<LPARAM>(&ctx));
        write_windows_doc(ctx);

        const WindowInfo* top = best_top(ctx);
        const WindowInfo* cef = best_cef(ctx);
        if (!top && !cef) {
            dlog("no visible Discord Overlay window intersects the game client "
                 "rect (top=%d cef=%d); ordinary Discord windows rejected",
                 ctx.ntop, ctx.ncef);
            return false;
        }

        m_top = top ? top->hwnd : nullptr;
        m_cef = cef ? cef->hwnd : nullptr;
        if (top) {
            dlog("accepted Discord top-level hwnd=0x%llX class=%s title=%s",
                 (unsigned long long)(ULONG_PTR)top->hwnd, top->cls, top->title);
        }
        if (cef) {
            dlog("accepted Discord CEF child hwnd=0x%llX class=%s",
                 (unsigned long long)(ULONG_PTR)cef->hwnd, cef->cls);
        }
        m_target = m_top ? m_top : m_cef;
        return true;
    }

    // --------------------------------------------------------- geometry ---
    bool compute_geometry()
    {
        if (!m_target || !IsWindow(m_target)) return false;
        if (!m_game || !IsWindow(m_game)) m_game = find_game_window();

        RECT game_client{};
        if (!m_game || !GetClientRect(m_game, &game_client) ||
            !rect_nonzero(game_client))
            return false;

        POINT game_origin{ 0, 0 };
        POINT target_origin{ 0, 0 };
        if (!ClientToScreen(m_game, &game_origin)) return false;
        if (!ClientToScreen(m_target, &target_origin)) return false;

        const UINT gw = (UINT)(game_client.right - game_client.left);
        const UINT gh = (UINT)(game_client.bottom - game_client.top);
        if (!gw || !gh) return false;

        m_vp_x = game_origin.x - target_origin.x;
        m_vp_y = game_origin.y - target_origin.y;

        if (gw != m_w || gh != m_h) {
            if (!resize(gw, gh)) return false;
        }

        if (m_rung == Rung::DCOMP_CHILD ||
            m_rung == Rung::DCOMP_TOP || m_rung == Rung::DCOMP_CEF) {
            if (m_visual) {
                const float scale = dpi_scale(m_target);
                m_visual->SetOffsetX((float)m_vp_x / scale);
                m_visual->SetOffsetY((float)m_vp_y / scale);
                if (m_dcomp) m_dcomp->Commit();
            }
        }
        return true;
    }

    static float dpi_scale(HWND hwnd)
    {
        HDC dc = GetDC(hwnd);
        if (!dc) return 1.0f;
        const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(hwnd, dc);
        return dpi > 0 ? (float)dpi / 96.0f : 1.0f;
    }

    // ---------------------------------------------------------- ladder ----
    bool create_render()
    {
        if (!m_top && !m_cef) acquire_targets();

        // Rung 0: our own child window parented into Discord's overlay, DX11 +
        // DirectComposition.  The DComp target is same-process, so Windows
        // allows it even though Discord owns the parent.  Decisive test for
        // whether a layered parent still composites a child's DComp visual.
        HWND parent = m_top ? m_top : m_cef;
        if (parent) {
            if (create_child_target(parent)) {
                if (create_dx11_dcomp(m_child)) {
                    if (!init_dx11_imgui()) { release_render(); return false; }
                    m_rung = Rung::DCOMP_CHILD;
                    m_target = m_child;
                    dlog("surface=discord/child parent=0x%llX child=0x%llX",
                         (unsigned long long)(ULONG_PTR)parent,
                         (unsigned long long)(ULONG_PTR)m_child);
                    return true;
                }
                dlog("child DComp target failed; trying cross-process rungs");
                destroy_child();
            }
        }

        // Rung 1: top-level Discord HWND, DX11 + DirectComposition.
        if (m_top) {
            m_target = m_top;
            if (create_dx11_dcomp(m_top)) {
                if (!init_dx11_imgui()) { release_render(); return false; }
                m_rung = Rung::DCOMP_TOP;
                dlog("surface=discord/dcomp hwnd=0x%llX",
                     (unsigned long long)(ULONG_PTR)m_top);
                return true;
            }
            dlog("rung1 (discord/dcomp top) failed");
        }

        // Rung 2: CEF child, DX11 + DirectComposition.
        if (m_cef) {
            m_target = m_cef;
            if (create_dx11_dcomp(m_cef)) {
                if (!init_dx11_imgui()) { release_render(); return false; }
                m_rung = Rung::DCOMP_CEF;
                dlog("surface=discord/cef hwnd=0x%llX",
                     (unsigned long long)(ULONG_PTR)m_cef);
                return true;
            }
            dlog("rung2 (discord/cef) failed");
        }

        // Rung 3: D3D9Ex on the best available Discord HWND.
        HWND d9target = m_top ? m_top : m_cef;
        if (d9target) {
            m_target = d9target;
            if (create_d3d9(d9target)) {
                if (!ImGui_ImplDX9_Init(m_d9dev)) {
                    dlog("ImGui_ImplDX9_Init failed");
                    release_render();
                    return false;
                }
                m_rung = Rung::D3D9;
                dlog("surface=discord/d3d9 hwnd=0x%llX",
                     (unsigned long long)(ULONG_PTR)d9target);
                return true;
            }
            dlog("rung3 (discord/d3d9) failed");
        }

        return false;
    }

    bool init_dx11_imgui()
    {
        if (!ImGui_ImplDX11_Init(m_dev, m_ctx)) {
            dlog("ImGui_ImplDX11_Init failed");
            return false;
        }
        return true;
    }

    bool create_dx11_dcomp(HWND target)
    {
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.BufferCount = 2;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.SampleDesc.Count = 1;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        sd.Width = m_w ? m_w : 1;
        sd.Height = m_h ? m_h : 1;

        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                       flags, &fl, 1, D3D11_SDK_VERSION,
                                       &m_dev, nullptr, &m_ctx);
        if (FAILED(hr)) { hresult_log("D3D11CreateDevice", hr); return false; }

        if (FAILED(m_dev->QueryInterface(__uuidof(IDXGIDevice),
                                         (void**)&m_dxgi))) {
            dlog("QueryInterface(IDXGIDevice) failed");
            return false;
        }

        IDXGIAdapter* adapter = nullptr;
        if (FAILED(m_dxgi->GetAdapter(&adapter)) || !adapter) {
            dlog("IDXGIDevice::GetAdapter failed");
            return false;
        }
        IDXGIFactory2* factory = nullptr;
        const HRESULT fhr = adapter->GetParent(__uuidof(IDXGIFactory2),
                                               (void**)&factory);
        adapter->Release();
        if (FAILED(fhr) || !factory) {
            hresult_log("GetParent(IDXGIFactory2)", fhr);
            return false;
        }
        hr = factory->CreateSwapChainForComposition(m_dev, &sd, nullptr, &m_sc);
        factory->Release();
        if (FAILED(hr)) { hresult_log("CreateSwapChainForComposition", hr); return false; }

        ID3D11Texture2D* back = nullptr;
        hr = m_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
        if (FAILED(hr) || !back) { hresult_log("GetBuffer", hr); return false; }
        hr = m_dev->CreateRenderTargetView(back, nullptr, &m_rtv);
        back->Release();
        if (FAILED(hr)) { hresult_log("CreateRenderTargetView", hr); return false; }

        hr = DCompositionCreateDevice(m_dxgi, __uuidof(IDCompositionDevice),
                                      (void**)&m_dcomp);
        if (FAILED(hr)) { hresult_log("DCompositionCreateDevice", hr); return false; }

        hr = m_dcomp->CreateTargetForHwnd(target, TRUE, &m_ctarget);
        if (FAILED(hr)) { hresult_log("CreateTargetForHwnd", hr); return false; }

        hr = m_dcomp->CreateVisual(&m_visual);
        if (FAILED(hr)) { hresult_log("CreateVisual", hr); return false; }

        m_visual->SetContent(m_sc);
        m_ctarget->SetRoot(m_visual);
        m_dcomp->Commit();
        return true;
    }

    bool create_d3d9(HWND target)
    {
        HRESULT hr = Direct3DCreate9Ex(D3D_SDK_VERSION, &m_d3d9);
        if (FAILED(hr) || !m_d3d9) { hresult_log("Direct3DCreate9Ex", hr); return false; }

        D3DPRESENT_PARAMETERS pp{};
        pp.BackBufferWidth = m_w ? m_w : 1;
        pp.BackBufferHeight = m_h ? m_h : 1;
        pp.BackBufferFormat = D3DFMT_A8R8G8B8;
        pp.BackBufferCount = 1;
        pp.MultiSampleType = D3DMULTISAMPLE_NONE;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.hDeviceWindow = target;
        pp.Windowed = TRUE;
        pp.EnableAutoDepthStencil = FALSE;
        pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        m_d9pp = pp;

        hr = m_d3d9->CreateDeviceEx(
            D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, target,
            D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED,
            &pp, nullptr, &m_d9dev);
        if (FAILED(hr)) {
            hresult_log("CreateDeviceEx(HAL)", hr);
            hr = m_d3d9->CreateDeviceEx(
                D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, target,
                D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED,
                &pp, nullptr, &m_d9dev);
            if (FAILED(hr)) { hresult_log("CreateDeviceEx(SW)", hr); return false; }
        }
        return true;
    }

    bool resize(UINT w, UINT h)
    {
        if (w == 0 || h == 0) return false;

        if (m_rung == Rung::D3D9) {
            if (!m_d9dev) return false;
            // ImGui's DX9 font texture lives in D3DPOOL_DEFAULT, so release
            // its device objects before Reset and rebuild them afterwards.
            ImGui_ImplDX9_InvalidateDeviceObjects();
            m_d9pp.BackBufferWidth = w;
            m_d9pp.BackBufferHeight = h;
            const HRESULT hr = m_d9dev->Reset(&m_d9pp);
            if (FAILED(hr)) { hresult_log("D3D9 Reset", hr); return false; }
            ImGui_ImplDX9_CreateDeviceObjects();
            m_w = w; m_h = h;
            return true;
        }

        if (!m_sc) return false;
        safe_rel(m_rtv);
        HRESULT hr = m_sc->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) { hresult_log("ResizeBuffers", hr); return false; }

        ID3D11Texture2D* back = nullptr;
        hr = m_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
        if (FAILED(hr) || !back) { hresult_log("GetBuffer(resize)", hr); return false; }
        hr = m_dev->CreateRenderTargetView(back, nullptr, &m_rtv);
        back->Release();
        if (FAILED(hr)) { hresult_log("CreateRenderTargetView(resize)", hr); return false; }

        if (m_rung == Rung::DCOMP_CHILD && m_child) {
            SetWindowPos(m_child, nullptr, 0, 0, (int)w, (int)h,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }

        m_w = w; m_h = h;
        if (m_dcomp) m_dcomp->Commit();
        return true;
    }

    void release_render()
    {
        if (m_rung == Rung::D3D9) ImGui_ImplDX9_Shutdown();
        else if (m_rung == Rung::DCOMP_CHILD || m_rung == Rung::DCOMP_TOP ||
                 m_rung == Rung::DCOMP_CEF)
            ImGui_ImplDX11_Shutdown();

        safe_rel(m_rtv);
        safe_rel(m_sc);
        safe_rel(m_visual);
        safe_rel(m_ctarget);
        safe_rel(m_dcomp);
        safe_rel(m_dxgi);
        safe_rel(m_ctx);
        safe_rel(m_dev);
        safe_rel(m_d9dev);
        safe_rel(m_d3d9);
        destroy_child();
        m_rung = Rung::NONE;
    }

    // ------------------------------------------------------------ state ---
    static DiscordOverlaySurface* s_active;

    HWND m_game = nullptr;
    HWND m_top = nullptr;
    HWND m_cef = nullptr;
    HWND m_target = nullptr;
    HWND m_input = nullptr;
    HWND m_child = nullptr;
    HWND m_child_parent = nullptr;
    Rung m_rung = Rung::NONE;

    bool m_initialized = false;
    bool m_imgui_ready = false;
    bool m_menu_open = false;

    UINT m_w = 0, m_h = 0;
    int  m_vp_x = 0, m_vp_y = 0;
    ULONGLONG m_last_acquire = 0;

    ID3D11Device* m_dev = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    IDXGISwapChain1* m_sc = nullptr;
    ID3D11RenderTargetView* m_rtv = nullptr;
    IDXGIDevice* m_dxgi = nullptr;
    IDCompositionDevice* m_dcomp = nullptr;
    IDCompositionTarget* m_ctarget = nullptr;
    IDCompositionVisual* m_visual = nullptr;

    IDirect3D9Ex* m_d3d9 = nullptr;
    IDirect3DDevice9Ex* m_d9dev = nullptr;
    D3DPRESENT_PARAMETERS m_d9pp{};
};

DiscordOverlaySurface* DiscordOverlaySurface::s_active = nullptr;

IOverlaySurface* make_discord_overlay_surface()
{
    auto* s = new DiscordOverlaySurface();
    return s;
}

bool discord_process_running()
{
    return discord_pids().n > 0;
}
