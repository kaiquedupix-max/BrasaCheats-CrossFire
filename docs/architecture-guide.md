# CrossFire Overlay and Driver: Architecture, Offsets, and Verification

This guide describes the implementation in `crossfire_opencode` as it exists
in the source tree, and separates code that is present from behavior that has
not been confirmed at runtime. It is intended as a map for someone new to this
project, not as a claim that every feature has passed an in-game test.

## Evidence boundary

The source review and package build were checked on 2026-12-05. The clean
source snapshot builds both the overlay and loader. Resource verification
confirmed the embedded overlay and rejected legacy mapper/driver resource IDs.
The build embeds only UI/configuration assets; it does not build or embed a
driver or mapper. No loader runtime, driver load, or CrossFire match test was
performed for this update.

Use these terms when reading the status notes:

- **Source-confirmed** means the behavior is directly visible in the checked-in
  code.
- **Log-observed** means a retained log contains the event; it may be from an
  earlier run and is not a fresh test.
- **Unverified** means the source has a path for it, but the available evidence
  does not establish that it works correctly in the current game build.

## System at a glance

```text
loadercf/build/BrasaCheats_CrossFire.exe (optional launcher)
   ├── embeds overlay, defaults, and UI assets
   └── starts the separately installed signed nvvhci service before waiting
       for CrossFire

nvvhci (separately installed signed driver service, build 4079)
   └── exposes \\.\Kdrv4Mc

crossfire_overlay.exe (or a direct-build executable such as audiodg2.exe)
   ├── data worker ──> GameData ──> ESP / skeleton / HUD drawing
   ├── render loop ──> ImGui ──> Discord or anchored Stream Mode surface
   ├── aim path ─────> Kdrv4Mc mouse IOCTL, or SendInput fallback
   └── optional visibility trace
          └── Kdrv4Mc TRACE IOCTL ──> APC query in the game process

CrossFire process
   ▲
   │ existing compatible Kdrv4-family IOCTL device
   │ registration, reads, base/module lookup, and supported queries
   │
Kdrv4Mc.sys = signed installed read device + MouClass input + diagnostics + optional trace
Kdrv4.sys   = legacy/fallback device implementation; not bundled by loadercf
```

`drv_open()` opens an already-present, version-checked device; it does not load
or create a driver. It tries the `Kdrv4Mc`, `NtPort`, and `Kdrv4` DOS aliases,
then enumerates compatible `Kdrv4_*` device names. The client requires build
ID `4079`. Game-memory reads go through this device protocol, not
`ReadProcessMemory` or `WriteProcessMemory`; the user-mode client has no game
memory-write or weapon-patch path. The installed signed `Kdrv4Mc` driver also
implements the read/query IOCTLs used by `drv.cpp`, in addition to mouse input
and diagnostics.

The optional visibility trace is a separate exception: when both trace
addresses are configured, `Kdrv4Mc` can queue a small APC stub for a query in
the game process. The current checked feature files omit those addresses, so
the trace path defaults off. There is no DLL injection path in the reviewed
client.

## Loader package and launch sequence

`loadercf/` is the standalone launcher package, separate from the direct
overlay executable. From `loadercf/`, `build_loadercf.bat` produces
`build/BrasaCheats_CrossFire.exe` by compiling the current overlay, compiling
the loader, and embedding the overlay/default configuration/UI assets.

The build does not create a driver image and does not embed or invoke a mapper.
The signed `nvvhci` service is installed separately. `crossfire_opencode/build.bat`
and the root `build2.bat` are alternate direct overlay builds; executable names
and working directories differ.

At runtime the loader requires elevation, elevated Discord, and CrossFire not
already running. It extracts its UI/overlay assets and probes the existing
`Kdrv4Mc` device at process startup, then runs its service-status/login/update
flow. When
the user starts the session, it checks the device identity and requires the
`nvvhci` service to be running. If the device is absent, it starts only the
installed `nvvhci` service, after checking again that CrossFire is closed, then
validates the build. An unidentified or mismatched device causes startup to
stop rather than stack another driver. After validation it waits for
`crossfire.exe`, launches the packaged overlay with
`%LOCALAPPDATA%\\BrasaCheats\\CrossFire` as its working directory, and monitors
CrossFire, Discord, the overlay process, and a named stop event. The loader
signals the overlay to exit when its monitored lifecycle ends; it never maps
or reloads a driver while CrossFire is running.

The overlay and `features.json` are extracted under
`%LOCALAPPDATA%\\BrasaCheats\\CrossFire`; an existing `features.json` is
preserved so user settings survive package updates. No mapper or driver
payload is extracted. The loader's driver identity log is
`%LOCALAPPDATA%\\BrasaCheats\\loadercf_driver.log`. Because the overlay's
working directory is the persistent CrossFire folder, its
`audiosvc_diag.log`, `crossfire_menu.ini`, and relative-path diagnostics are
written there.

## Startup and frame flow

### Overlay startup

`wWinMain` in [`overlay.cpp`](../crossfire_opencode/src/overlay.cpp):

1. Loads `features.json` from the process's **current working directory**.
2. Loads `crossfire_menu.ini` for Aim/Visuals/Config choices and creates a
   single-instance mutex.
3. Requires Discord, opens a compatible existing build-4079 device through
   `drv_open()`, finds CrossFire, and opens a synchronization-only process
   handle. `drv_open()` does not load a driver.
4. Creates the lifecycle stop event, initializes mouse input and the optional
   trace client, then retries surface setup until it succeeds or shutdown is
   requested.
5. Starts the data worker and the render/message loop.

The Discord surface's rendering ladder in
[`DiscordOverlaySurface.cpp`](../crossfire_opencode/src/overlay/DiscordOverlaySurface.cpp) is:

1. A child window owned by this process and parented to the matched Discord
   overlay window, with DX11/DirectComposition.
2. DX11/DirectComposition on the Discord top-level window.
3. DX11/DirectComposition on the matched CEF child.
4. D3D9Ex on the best available Discord window.

If all four fail, `overlay.cpp` retries Discord surface initialization; it has
no standalone fallback. `OwnWindowSurface` is selected only while Stream Mode
is enabled, the visible Discord Overlay is anchored over CrossFire, and
capture exclusion on the owned window succeeds. Capture exclusion is never
applied to Discord. If the anchor disappears, the owned window is hidden. The
surface abstraction is in
[`IOverlaySurface.hpp`](../crossfire_opencode/src/overlay/IOverlaySurface.hpp).

These are source paths, not a guarantee that a particular package displayed
correctly. A prior live check confirmed the Discord target appeared over
CrossFire, but the latest packaged loader/overlay has not been visually
verified. A `surface=discord/...` log entry by itself proves initialization,
not visible pixels.

### Data worker and renderer

`data_worker()` in `overlay.cpp` periodically finds CrossFire, calls
`game_connect()`, and checks that the process base has not disappeared or
changed. It hot-reloads features about every 500 ms. Player/camera reads are
sampled at the configured `esp_hz` rate (clamped to 1–240); aim logic runs on
each worker iteration.

The render loop consumes a shared `GameData` snapshot. `esp.cpp` projects world
positions through the camera matrices and draws configured ESP elements via
ImGui. Visible/invisible colors, teammate display, team colors, and separate
enemy/teammate skeleton colors affect drawing; they do not provide a more
accurate visibility test. `Player::visible` is only as reliable as whichever
classifier populated it.

### Menu, feature gates, and saved settings

The menu has three tabs:

- **Aim:** bind/toggle behavior, FOV, smoothing, per-tick step limit, target
  priority, teammate/visibility filters, and optional auto-action. The mannequin
  picker lets multiple CrossFire semantic joints be selected. At the start of a
  bind activation, the aim path randomly chooses one selected joint and keeps
  that joint for the activation.
- **Visuals:** ESP boxes and style, health/name/team/distance labels, skeleton
  and colors, view filtering, aim line, and refresh rate.
- **Config:** Stream Mode, Hide Watermark, profile/player/camera status, Save
  config / Load config, and expandable reader diagnostics.

The JSON feature flags and menu settings are separate gates. For example,
`features.json` must permit aim before the menu's Aim setting can run; trigger
input also needs both the JSON trigger gate and the menu's Auto action option.
The menu's settings are persisted to `crossfire_menu.ini`; `features.json`
holds runtime gates and `esp_hz`. The loader starts the overlay with its
persistent CrossFire folder as the working directory, so these files persist
between packaged runs. The menu does not expose World or weapon-patch controls.

## Driver responsibilities

| Component | Responsibility in this project |
|---|---|
| `driver/` / legacy Kdrv4 | Alternate compatible device implementation and aliases; not embedded by `loadercf`. |
| `drivers/kdrv4-mouclass/driver4mc.c` / `Kdrv4Mc` | Driver embedded by `loadercf`; version handshake, read/query IOCTLs, MouClass mouse input, diagnostic ring, and optional trace. |
| `shared/kdrv4mc_shared.h` | Shared IOCTL codes and packet layouts. |
| `crossfire_opencode/src/drv.cpp` | Opens an existing compatible build-4079 endpoint, chunks memory reads into IOCTL requests, and tracks counters; it does not load a driver. |
| `crossfire_opencode/src/aim.cpp` | Opens Kdrv4Mc for mouse input; selects that path when available, otherwise falls back to `SendInput`. |
| `crossfire_opencode/src/visapc.cpp` | Sends the 56-byte `KDRV4MC_TRACE_PKT` and returns the driver's `visible` byte as 1/0, or -1 on error. |

There is no game-memory write or weapon-patch pathway in this client.

### Key entry points

| Function | What it does |
|---|---|
| `wWinMain()` / `init_surface()` | Initializes devices and chooses the overlay surface. |
| `data_worker()` | Connects to the game, samples `GameData`, applies feature gates, and runs aim logic. |
| `game_connect()` / `game_read()` | Selects a game profile, then reads the current frame through the reader. |
| `drv_open()` / `drv_read()` | Opens an existing compatible device and issues read IOCTLs; it never loads one. |
| `aim_input_init()` / `aim_run()` | Chooses Kdrv4Mc or SendInput, then computes and sends mouse movement; it does not write view angles. |
| `vis_update()` / `visapc_query()` | Selects the current visibility classifier and, when configured, sends a trace request. |
| `KdrvHandleTrace()` / `HandleIoctl()` | Builds and dispatches the optional Kdrv4Mc trace request in the driver. |

## Player discovery and offset provenance

### Profile selection

`game_connect()` in `src/reader.cpp` first registers the PID and finds the main
image base. It then selects among three paths:

- **Full BR profile (`profile == 1`)**: the CrossFire image size matches
  `sdk_br::CrossfireImageSize`, the `cshell` module is present, and its image
  size matches `sdk_br::ShellImageSize`.
- **BR camera-only profile (`profile == 2`)**: the CrossFire image size matches,
  but the full shell profile is not available. Camera reads may work while
  player discovery is unavailable; the reader can later promote to the full
  profile if it resolves the shell.
- **Generic path (`profile == 0`)**: the image does not match the BR profile
  gate, so the generic shell/draw-primitive resolver is used.

These size checks prevent the BR-specific layout from being selected for an
arbitrary executable. They do not prove that a matching binary still has the
expected data at every address.

### Where the offsets come from

| Offset family | Provenance recorded in source | How the reader uses it |
|---|---|---|
| Generic player/object/shell fields in `src/offsets.h` | The header identifies a public CrossFire DMA project's x64 class dump, cross-checked against DUMPARAM output. It explicitly rejects the older 32-bit layout. | Generic reader resolves globals and validates pointers, ranges, and object data before using them. |
| `sdk_br` image sizes, RVAs, slots, and object layout in `src/offsets.h` | The header describes this as a separate live BR SDK dump. Its selection is guarded by the image-size checks above. | Shell and object vtables are checked; player properties are resolved through vtable getter layouts and runtime plausibility checks. |
| Build-5473 named skeleton nodes | `src/offsets.h` and `src/skeleton.h` identify the named-node rig; the retained generated declarations are in [`crossfire_opencode/sdk/cf-sdk.h`](../crossfire_opencode/sdk/cf-sdk.h). | The reader maps semantic names such as head, neck, pelvis, and limbs to pose nodes and samples their matrices. |
| Generic shell/draw-primitive globals | `reader.cpp` searches for registered interface strings and their references, then validates and caches resolved addresses. | This is a runtime resolver, not a fixed RVA table. |
| Visibility trace function/interface | `is_fn_rva` and `is_iface_rva` are loaded from `features.json`; they are not populated by the offsets header. | A nonzero function RVA plus an open Kdrv4Mc handle enables the APC query path. Current checked configs omit both values. |

### A few important address anchors

These are examples from the source tables, not a complete offset dump. Their
meaning depends on the selected profile:

| Profile / base | Name | Value | Meaning |
|---|---|---:|---|
| BR image-size gate | `CrossfireImageSize` | `0x041D5000` | Expected CrossFire image size. |
| BR shell module | `ShellImageSize` | `0x0A753000` | Expected shell-module image size. |
| BR shell-module base | `ShellPointerRva` | `0x05450040` | Global containing a candidate shell pointer. |
| BR shell-module base | `ShellObjectRva` | `0x05B1EF20` | Static shell-object fallback. |
| CrossFire image base | `CameraToWorldRva` / `ProjectionRva` | `0x011C9F5C` / `0x011CA01C` | Camera transform and projection matrices. |
| BR shell object | `PlayerSlots` / `PlayerSlotCount` | `+0x10` / `31` | Player-pointer table and its slot count. |
| BR object | `ObjectPosition` / `ObjectModel` | `+0x240` / `+0x17A0` | World position and model pointer. |
| BR object | `ObjectPoseCache` | `+0x29E0` | Pose data and nearby pose metadata. |
| Generic player layout | `player::Object` / `player::Health` | `+0x8` / `+0x4C` | Generic-path fields; do not apply to the BR getter-backed layout. |

For BR player values such as object, health, client ID, and team, `SlotObject`,
`SlotHealth`, `SlotClientID`, and `SlotTeam` identify virtual getter slots; they
are not byte offsets into a BR player structure. The reader decodes the getter
instruction and validates its result.

The source also contains a live x64 instruction decoder for BR getter methods.
That makes discovery more resilient than blindly reading every structure at a
fixed field offset, but it is still dependent on the selected build and the
reader's validation heuristics. Comments such as “SDK verified” are provenance
notes, not a promise that the offset applies to every CrossFire release.

### Useful reader functions

| Function | Role |
|---|---|
| `game_connect()` | Registers the process, identifies its base/modules, and selects a profile. |
| `read_br_frame()` | Reads the BR shell, local slot, players, and per-frame game state. |
| `br_read_camera()` | Reads and validates the BR camera transforms and derives view/projection state. |
| BR getter/layout resolver helpers | Decode selected virtual getter instructions and validate their results. |
| Named-pose reader helpers | Resolve model node names and read active pose matrices for skeleton data. |
| `drv_read()` | Sends Kdrv4 read IOCTLs; it does not access the target with Win32 RPM. |

### Match transitions and short read gaps

The BR reader clears slot metadata, pose rigs, and failed-field retry state when
it detects a process change, map change, map entry, or local-player identity
change (local slot or raw local-player pointer). Those are its match-context
signals; they do not prove every transition is detected if the game reuses all
of those values.

Two bounded caches hide brief asynchronous read failures:

- Each named bone can reuse its last valid sample for up to **120 ms**.
- A player slot can reuse its last complete `Player` snapshot for up to
  **250 ms**, but only while the slot still contains the same player pointer.

This is last-sample retention, not interpolation or a fresh read. A retained
position can therefore be briefly stale. The Config tab and `kickstat` log
report retained players separately (`scan_stale_player_count` / `stale=`), so
they can be distinguished from newly validated samples.

## Visibility: actual behavior and limits

The name `visible` is broader than the current default behavior:

1. **Camera frustum**: `vis_camera_frustum()` returns true when the head, body
   position, or feet project to positive clip `w` and normalized x/y within
   `[-1, 1]`. It is an on-screen test, not a wall/line-of-sight test; it does
   not test clip depth, BSP, collision, smoke, or occlusion.
2. **Candidate-byte correlator**: when visibility is enabled, `vischeck.cpp`
   samples eight bytes at `CharFX + 0x1D0CC .. +0x1D0D3` and compares them with
   a heuristic “truth” made from distance, camera angle, body separation, and
   frustum. This is a proxy label, not independently labeled wall visibility.
   A field is accepted only after the implemented sample and 95%-in-both-
   directions gates pass.
3. **Optional APC trace**: when `is_fn_rva` is nonzero and Kdrv4Mc is open,
   `vis_update()` schedules one player query per call. The ray currently goes
   from `local.pos` to `target.head`; it is not built from a separately
   validated camera origin. `driver4mc.c` fills the query flags and queues the
   stub to a non-terminating process thread, then polls for completion for up
   to 50 ms. The user client treats packet errors as failure; the visibility
   caller keeps the previous state on an APC error. The code interprets the
   engine return byte as visible/blocked, but that meaning and the query
   structure have not been confirmed in-game.

The checked `build/features.json`, `build2/features.json`, and
`loadercf/features.json` omit both trace RVA keys. `features.cpp` defaults them
to zero, so the APC path is inactive in those configurations. The
`vis_update()` gate checks for a nonzero function address and an open device; it
does not independently validate the configured interface address. No
`[VisApc]` or `[KDRV4MC:TRACE]` entries were found in the retained logs checked
for this guide. No accepted candidate result was present in the artifacts
either, so camera-frustum classification is the established default. There is
no integrated BSP/map-geometry fallback.

See [`vischeck-analysis.md`](vischeck-analysis.md) for the
candidate correlator and its gates.

## Runtime settings and their scope

`features_load()` opens the literal filename `features.json` relative to the
current working directory and polls it approximately every 500 ms. These are
runtime feature gates, not the saved menu profile:

| JSON key | Scope |
|---|---|
| `vis_on` | Enables the visibility classifier/candidate sampling. |
| `esp_on` (`esp_enabled` is accepted as a legacy key) | ESP master gate. |
| `skel_on` | Skeleton master gate. |
| `aim_on` | Aim master gate; the Aim tab must also enable tracking. |
| `trig_on` | Auto-action master gate; the Aim tab's Auto action must also be on. |
| `ov_v`, `vis_vo`, `aim_vo` | Visible-only gates; the `vis_vo` key is retained as a legacy ESP setting. |
| `esp_hz` | Player/camera/bone sampling rate, clamped to 1–240 Hz. |
| `handle_mode`, `test_cell`, `debug_hud` | Diagnostic/test settings. |
| `is_fn_rva`, `is_iface_rva` | Optional APC trace configuration; zero/absent means disabled. |

With no file, source defaults allow ESP, skeleton, and aim, but disable the
trigger gate and leave both APC RVAs zero. Packaged `features.json` files can
override those defaults. The `loadercf` package starts from
`loadercf/features.json`; extraction preserves an existing runtime file, so
updating the loader does not silently reset those user settings.

The Aim/Visuals/Config profile is separately stored in `crossfire_menu.ini`.
The refresh slider updates `esp_hz` in `features.json`; Save/Load config works
on `crossfire_menu.ini`. For the packaged loader both files are under
`%LOCALAPPDATA%\\BrasaCheats\\CrossFire`, because that is the overlay process's
working directory. For a direct build, the current working directory determines
which files are read; the executable's location alone does not.

## Verification status

| Area | Evidence found | Status |
|---|---|---|
| Loader + overlay package | `loadercf/build_loadercf.bat` completed from the clean source snapshot on 2026-12-05; embedded overlay verification passed and legacy payload IDs were absent. | Compilation/resource verification passed; loader was not launched and driver was not loaded/remapped. |
| Kdrv4-family memory-client route | `drv.cpp` verifies build ID `4079` and opens an existing compatible device; older retained logs show driver build `4078`. | Source-confirmed; no version handshake was run against a live driver during this update. |
| Overlay selection | Normal mode renders through Discord. Stream Mode requires the visible Discord anchor and excludes only the owned top-level window from capture. A prior live check confirmed the Discord target appeared over CrossFire. | Prior normal-surface visual confirmation; latest package and Stream Mode still need live verification. |
| BR reader | Retained logs contain frames reporting a valid camera and player counts. The same root log contains repeated `object getter unresolved` diagnostics and a `lobj=0` kickstat field. Cache reset and 120/250 ms retention are source-confirmed. | Partial runtime evidence; the current match-transition and player-retention behavior has not been live-tested. |
| Skeleton drawing | Named-node extraction and connection topology exist in source. Project notes report an earlier visual success, but the checked log snapshot does not establish that the latest package rendered it correctly. | Implemented; latest package runtime result unverified. |
| Wall visibility / APC | APC code and packet are present, but both configured RVAs are zero in the checked configs; no trace markers were found. The return semantics are assumed by the caller. | Dormant in checked configs; runtime behavior unverified. |
| Candidate visibility byte | Correlator and acceptance gate are present; no `vischeck-auto.txt` result was present in the workspace. | No candidate accepted by available evidence. |
| Mouse input calibration | `aim_input_init()` selects Kdrv4Mc if it opens and otherwise selects SendInput. The dated calibration note reports a prior measurement, but it was not repeated for this guide. | Treat as run-specific; inspect `[Aim] input_path` in the relevant log. |

The retained logs are historical snapshots and differ by output directory.
They show that some parts of the path have run before, not that the current
loader package, driver, configuration, and game build have all been tested
together. For the input implementation and driver identity, see the
[function map](CODE_MAP.md#aiminput-srcaimcpp) and
[driver notes](driver-fork.md).

## Source map

- Loader source, resource map, and build instructions:
  [`loadercf/loadercf.cpp`](../loadercf/loadercf.cpp),
  [`loadercf/loadercf.rc`](../loadercf/loadercf.rc),
  [`loadercf/build_loadercf.bat`](../loadercf/build_loadercf.bat),
  [`loadercf/README.md`](../loadercf/README.md)
- Overlay lifecycle and worker: [`overlay.cpp`](../crossfire_opencode/src/overlay.cpp)
- Surface interface and implementations: [`src/overlay/`](../crossfire_opencode/src/overlay/)
- Player, camera, profile, and bone reads: [`reader.cpp`](../crossfire_opencode/src/reader.cpp)
- Structures and profile constants: [`offsets.h`](../crossfire_opencode/src/offsets.h),
  [`game.h`](../crossfire_opencode/src/game.h), [`skeleton.h`](../crossfire_opencode/src/skeleton.h)
- ESP drawing and visual state: [`esp.cpp`](../crossfire_opencode/src/esp.cpp),
  [`esp.h`](../crossfire_opencode/src/esp.h)
- Visibility classifier and candidate correlator: [`vischeck.cpp`](../crossfire_opencode/src/vischeck.cpp)
- APC trace client: [`visapc.cpp`](../crossfire_opencode/src/visapc.cpp),
  [`visapc.h`](../crossfire_opencode/src/visapc.h)
- Aim and multi-hitbox menu: [`aim.cpp`](../crossfire_opencode/src/aim.cpp),
  [`menu.cpp`](../crossfire_opencode/src/menu.cpp)
- Kdrv4Mc read/input/trace implementation:
  [`drivers/kdrv4-mouclass/driver4mc.c`](../drivers/kdrv4-mouclass/driver4mc.c)
- Shared trace packet: [`shared/kdrv4mc_shared.h`](../shared/kdrv4mc_shared.h)
