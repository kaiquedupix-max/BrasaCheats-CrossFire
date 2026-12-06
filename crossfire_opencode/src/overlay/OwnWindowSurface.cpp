// OwnWindowSurface — DX11 + DirectComposition transparent layered window.
// This is the original overlay renderer, refactored behind IOverlaySurface.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <dwmapi.h>
#include "IOverlaySurface.hpp"
#include "InputCapture.hpp"
#include "../menu.h"
#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx11.h"

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static bool s_menu_open  = false;
static bool s_destroying = false;
static HWND s_game_hwnd  = nullptr; // kept in sync by OwnWindowSurface::setGameHwnd

static LRESULT CALLBACK own_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INPUT) {
        get_input_capture().onWmInput(lp);
        return 0;
    }
    if (msg == WM_NCHITTEST   && s_menu_open) return HTCLIENT;
    if (msg == WM_MOUSEACTIVATE) return s_menu_open ? MA_ACTIVATE : MA_NOACTIVATE;
    if (msg == WM_SETCURSOR) {
        if (get_input_capture().onWmSetCursor()) return TRUE;
        if (s_menu_open) {
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
            return TRUE;
        }
    }
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_DESTROY)  {
        if (!s_destroying) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

template <class T> static void safe_rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

class OwnWindowSurface : public IOverlaySurface {
public:
    bool init(HWND /*gameHwnd*/) override
    {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = own_wnd_proc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"AudioDeviceGraph";
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;

        const DWORD ex = WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED    |
                         WS_EX_TRANSPARENT       | WS_EX_NOACTIVATE |
                         WS_EX_TOOLWINDOW        | WS_EX_TOPMOST;
        m_hwnd = CreateWindowExW(ex, wc.lpszClassName,
                                 L"", WS_POPUP,
                                 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
        if (!m_hwnd) return false;

        if (!create_device()) return false;

        const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        m_com_initialized = SUCCEEDED(co_hr);
        IMGUI_CHECKVERSION();
        m_imgui_context = ImGui::CreateContext();
        if (!m_imgui_context) return false;
        ImGui::GetIO().IniFilename = nullptr;
        menu_add_fonts();

        if (!ImGui_ImplWin32_Init(m_hwnd)) return false;
        m_win32_ready = true;
        if (!ImGui_ImplDX11_Init(m_device, m_ctx)) return false;
        m_dx11_ready = true;
        return true;
    }

    void shutdown() override
    {
        if (m_imgui_context) ImGui::SetCurrentContext(m_imgui_context);
        if (m_dx11_ready) {
            ImGui_ImplDX11_Shutdown();
            m_dx11_ready = false;
        }
        if (m_win32_ready) {
            ImGui_ImplWin32_Shutdown();
            m_win32_ready = false;
        }
        if (m_imgui_context) {
            ImGui::DestroyContext(m_imgui_context);
            m_imgui_context = nullptr;
        }
        safe_rel(m_rtv);
        safe_rel(m_swapchain);
        safe_rel(m_visual);
        safe_rel(m_dcomp_target);
        safe_rel(m_dcomp);
        safe_rel(m_dxgi_dev);
        safe_rel(m_ctx);
        safe_rel(m_device);
        if (m_hwnd) {
            s_destroying = true;
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
            s_destroying = false;
        }
        if (m_com_initialized) {
            CoUninitialize();
            m_com_initialized = false;
        }
    }

    HWND hwnd() override { return m_hwnd; }
    ID3D11Device* d3d11_device() override { return m_device; }
    bool beginFrame(FrameInfo& info) override
    {
        if (!m_w || !m_h) return false;
        static ULONGLONG s_last = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - s_last < 1000ULL / 240) { Sleep(1); return false; }
        s_last = now;
        info.w    = m_w;
        info.h    = m_h;
        info.vp_x = 0.0f;
        info.vp_y = 0.0f;
        return true;
    }

    void endFrame() override
    {
        const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        m_ctx->OMSetRenderTargets(1, &m_rtv, nullptr);
        m_ctx->ClearRenderTargetView(m_rtv, clear);
        D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)m_w, (float)m_h, 0.0f, 1.0f };
        m_ctx->RSSetViewports(1, &vp);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        m_swapchain->Present(1, 0);
    }

    void imguiNewFrame() override { ImGui_ImplDX11_NewFrame(); }

    void setMenuOpen(bool open) override
    {
        s_menu_open = open;
        // Input is polled; the window style is never touched.  Clicks therefore
        // also reach the game while the menu is open.
        if (open) {
            get_input_capture().beginCapture(m_hwnd, m_game_hwnd);
        } else {
            get_input_capture().endCapture(m_game_hwnd);
        }
    }

    void setGameHwnd(HWND h) override { m_game_hwnd = h; s_game_hwnd = h; }

    bool alive() override { return true; } // own window never dies on its own
    const char* name() const override { return "own"; }

    bool setCaptureExcluded(bool enabled)
    {
        if (!m_hwnd || !IsWindow(m_hwnd)) return false;
        const DWORD affinity = enabled ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
        if (!SetWindowDisplayAffinity(m_hwnd, affinity)) return false;
        DWORD actual = WDA_NONE;
        return GetWindowDisplayAffinity(m_hwnd, &actual) &&
               actual == affinity;
    }

    // Called by overlay.cpp when it moves/resizes the overlay window.
    void resize(UINT w, UINT h)
    {
        if (w == m_w && h == m_h) return;
        safe_rel(m_rtv);
        m_swapchain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
        ID3D11Texture2D* back = nullptr;
        m_swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
        m_device->CreateRenderTargetView(back, nullptr, &m_rtv);
        back->Release();
        m_w = w;
        m_h = h;
        // Required: DComp does not apply the new swapchain size until Commit().
        if (m_dcomp) m_dcomp->Commit();
    }

    // Expose the DX11 objects so overlay.cpp can still call ResizeBuffers via resize().
    void setSize(UINT w, UINT h) { m_w = w; m_h = h; }

private:
    bool create_device()
    {
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Format      = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.BufferCount = 2;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.SampleDesc.Count = 1;
        sd.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.AlphaMode   = DXGI_ALPHA_MODE_PREMULTIPLIED;
        sd.Width = sd.Height = 1;

        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                     &fl, 1, D3D11_SDK_VERSION, &m_device, nullptr, &m_ctx)))
            return false;

        if (FAILED(m_device->QueryInterface(__uuidof(IDXGIDevice), (void**)&m_dxgi_dev)))
            return false;

        IDXGIAdapter* adapter = nullptr;
        m_dxgi_dev->GetAdapter(&adapter);
        IDXGIFactory2* factory = nullptr;
        adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory);
        adapter->Release();

        HRESULT hr = factory->CreateSwapChainForComposition(m_device, &sd, nullptr, &m_swapchain);
        factory->Release();
        if (FAILED(hr)) return false;

        ID3D11Texture2D* back = nullptr;
        m_swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
        m_device->CreateRenderTargetView(back, nullptr, &m_rtv);
        back->Release();

        if (FAILED(DCompositionCreateDevice(m_dxgi_dev, __uuidof(IDCompositionDevice),
                                            (void**)&m_dcomp)))
            return false;
        if (FAILED(m_dcomp->CreateTargetForHwnd(m_hwnd, TRUE, &m_dcomp_target)))
            return false;
        if (FAILED(m_dcomp->CreateVisual(&m_visual)))
            return false;
        m_visual->SetContent(m_swapchain);
        m_dcomp_target->SetRoot(m_visual);
        m_dcomp->Commit();
        return true;
    }

    HWND                   m_hwnd         = nullptr;
    HWND                   m_game_hwnd    = nullptr;
    ID3D11Device*          m_device       = nullptr;
    ID3D11DeviceContext*   m_ctx          = nullptr;
    IDXGISwapChain1*       m_swapchain    = nullptr;
    ID3D11RenderTargetView* m_rtv         = nullptr;
    IDCompositionDevice*   m_dcomp        = nullptr;
    IDCompositionTarget*   m_dcomp_target = nullptr;
    IDCompositionVisual*   m_visual       = nullptr;
    IDXGIDevice*           m_dxgi_dev     = nullptr;
    UINT                   m_w = 0, m_h = 0;
    ImGuiContext*          m_imgui_context = nullptr;
    bool                   m_win32_ready = false;
    bool                   m_dx11_ready = false;
    bool                   m_com_initialized = false;
};

// Factory used by overlay.cpp.
IOverlaySurface* make_own_window_surface() { return new OwnWindowSurface(); }
// Downcast for resize — overlay.cpp calls this directly.
void own_window_resize(IOverlaySurface* s, UINT w, UINT h)
{
    static_cast<OwnWindowSurface*>(s)->resize(w, h);
}
bool own_window_set_capture_excluded(IOverlaySurface* s, bool enabled)
{
    return s && static_cast<OwnWindowSurface*>(s)->setCaptureExcluded(enabled);
}
