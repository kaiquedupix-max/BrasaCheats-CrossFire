# Overlay surfaces — current source behavior

For the whole program flow, memory/driver roles, and runtime evidence, see the
[architecture and verification guide](architecture-guide.md). This page is
limited to the overlay-surface selection and what the source establishes.

## Selection flow

`init_surface()` in `src/overlay.cpp` chooses the surface from the saved
Stream Mode preference:

```text
normal mode
  └── try DiscordOverlaySurface
       ├── success → use Discord surface
       └── failure → fail/retry while watchdogs are active

Stream Mode
  ├── visible Discord Overlay anchored to CrossFire?
  │    └── create owned top-level surface
  │         ├── capture exclusion succeeds → use owned surface
  │         └── failure → fall back to normal Discord surface
  └── anchor unavailable → use normal Discord surface
```

A successful Discord path is logged as `surface=discord/...`; Stream Mode is
logged as `surface=stream-own`. The normal path never falls back to a
standalone window.

### Discord rendering ladder

`DiscordOverlaySurface::create_render()` tries, in order:

1. An owned child window parented to the matched Discord overlay window, using
   DX11 and DirectComposition (`discord/child`).
2. DX11 and DirectComposition on the Discord top-level window.
3. DX11 and DirectComposition on a matched CEF child window.
4. D3D9Ex on the best available Discord window.

The selected path is exposed through `IOverlaySurface`. The implementation
also creates a hidden input window and uses the shared `InputCapture` path.
These facts describe source behavior; they do not establish that the
cross-process composition or menu input worked correctly on a particular
Windows/game/Discord combination.

### Own-window surface

`OwnWindowSurface` is selected only when Stream Mode is enabled and the visible
Discord Overlay window overlaps the CrossFire client. Capture exclusion is
applied to that owned window only; the Discord parent is never modified. If the
anchor disappears, the owned window is hidden. The surface delegates input
handling to `InputCapture`.

## Verification record

The retained root `audiosvc_diag.log` contains an earlier
`surface=discord/child` initialization line and window-audit entries. This is
log-observed initialization, not a visual/screenshot test. No overlay build or
live rendering/input test was run while writing the current documentation.

For controls on visible/invisible colors, teammate display, and skeleton colors,
see `src/esp.h` and the Visuals tab. These are rendering choices and do not
upgrade the visibility classifier.
