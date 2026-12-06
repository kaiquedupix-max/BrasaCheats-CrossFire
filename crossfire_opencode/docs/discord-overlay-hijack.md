# Discord overlay surface — current implementation

For the complete application/driver flow, see the
[architecture and verification guide](architecture-guide.md). This page
summarizes only the Discord surface. Older versions of this page contained
test checkboxes and implementation details that no longer describe the current
source; those historical checks are not current verification evidence.

## Current flow

`wWinMain()` in `src/overlay.cpp` calls `init_surface()`:

1. Discord must be running; otherwise `init_surface()` fails.
2. The program initializes `DiscordOverlaySurface`.
3. If Discord surface initialization fails, the outer loop retries while the
   CrossFire and Discord watchdogs remain active. No standalone surface is
   created.

`DiscordOverlaySurface` looks for a Discord overlay window whose owner is a
`Discord.exe` process and whose rectangle overlaps the CrossFire client area.
It records candidate windows in its diagnostic output. It then tries the
rendering ladder below.

## Rendering ladder

The current order in `DiscordOverlaySurface::create_render()` is:

1. Create a child window owned by this process, parent it to the matched
   Discord overlay window, and use DX11/DirectComposition on that child.
2. Use DX11/DirectComposition on the Discord top-level window.
3. Use DX11/DirectComposition on the matched CEF child window.
4. Use D3D9Ex on the top-level window or CEF child.

The selected route is logged as `surface=discord/child`,
`surface=discord/dcomp`, `surface=discord/cef`, or `surface=discord/d3d9`.
If all routes fail, the outer selector returns failure and retries; it does not
fall back to a standalone window.

This is not code running inside `Discord.exe`; the first route creates a
separate child window and parents it to a Discord window. The optional
Kdrv4Mc visibility APC is a different subsystem and targets the game process
when configured.

## Input and coordinates

The surface creates a hidden input window and uses the shared `InputCapture`
implementation to feed ImGui. `FrameInfo` reports the surface dimensions and
viewport offset consumed by the renderer. These implementation details do not
prove that clicks, cursor alignment, or composition behave correctly on every
Windows/Discord/CrossFire configuration.

## Evidence

The retained root `audiosvc_diag.log` contains a prior
`surface=discord/child` initialization event and window-audit records. This is
evidence that initialization reached that code path in an earlier run; it is
not a screenshot or a fresh visual/input test. No such test was performed for
the current documentation update.
