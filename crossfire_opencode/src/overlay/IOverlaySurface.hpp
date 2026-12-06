#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

struct ID3D11Device;

// Frame info filled by beginFrame().
struct FrameInfo {
    UINT  w = 0, h = 0;
    // Viewport offset: ESP coords (game-window-relative) need this added
    // so they land correctly on whatever window we're drawing into.
    float vp_x = 0.0f, vp_y = 0.0f;
};

struct IOverlaySurface {
    // Set up device, window/hwnd, initialise ImGui DX backend.
    virtual bool init(HWND gameHwnd) = 0;
    // Tear down ImGui DX backend, release device, restore any hijacked state.
    virtual void shutdown()          = 0;
    // The HWND ImGui Win32 backend is initialised against and whose messages we pump.
    virtual HWND hwnd()              = 0;
    // Returns false → skip this frame (device lost, invisible, Discord gone …).
    // On true: device is ready, info filled, Clear-transparent was NOT done yet —
    // the surface does that inside endFrame after RenderDrawData.
    virtual bool beginFrame(FrameInfo& info) = 0;
    // Clear transparent → BeginScene (D3D9) → RenderDrawData → EndScene → Present.
    // Caller must call ImGui::Render() before this.
    virtual void endFrame()          = 0;
    // ImGui_Impl<backend>_NewFrame — called once per frame before ImGui::NewFrame().
    virtual void imguiNewFrame()     = 0;
    // Menu open/close → manage clickthrough / focus on the surface HWND.
    virtual void setMenuOpen(bool open) = 0;
    // Update the menu's cached hit-test result. Discord surfaces use this to
    // make only the menu rectangle interactive without activating Discord.
    virtual void setMenuHitTest(bool /*inside*/) {}
    // Menu rectangle in screen coordinates, used by the Discord surface to
    // decide whether a foreign-window mouse message belongs to the menu.
    virtual void setMenuScreenRect(const RECT& /*r*/) {}
    // Update the game HWND used for coordinate offset calculation. Called whenever
    // update_view() locates or loses the game window. Default no-op for OwnWindowSurface.
    virtual void setGameHwnd(HWND /*h*/) {}
    // Returns false once the surface is permanently gone (e.g. Discord closed).
    virtual bool alive()             = 0;
    // Winner of the surface ladder, logged at startup and shown in the HUD.
    virtual const char* name() const { return "unknown"; }
    // D3D11 device backing this surface, or nullptr when the active rung is
    // D3D9.  Used by the menu to upload its PNG artwork.
    virtual ID3D11Device* d3d11_device() { return nullptr; }

    virtual ~IOverlaySurface() = default;
};
