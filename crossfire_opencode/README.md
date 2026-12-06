# Brasa Cheats — CrossFire x64

External CrossFire ESP + input-driven aim overlay. Game-memory reads use the
Kdrv4 driver IOCTL interface — not `OpenProcess` or `ReadProcessMemory`. The
client has no weapon-patch or game-memory-write path.
`Kdrv4Mc` also contains an optional APC trace path that can execute a small stub
in the game process when its RVAs are configured; the checked build configs
leave those RVAs at zero. See the
[architecture and verification guide](docs/architecture-guide.md).

## Build

From the repository root:

```bat
crossfire_opencode\build.bat
```

Output: `crossfire_opencode\build\audiodg2.exe`
Log file: `crossfire_opencode\build\audiosvc_diag.log`

Requires MSVC 2022 x64 and the Dear ImGui sources under
`third_party\imgui\` (including the Win32, DX9, and DX11 backends).

## Run

1. Driver build `4079` must already be loaded before launch (keep it loaded
   between matches). The client rejects older driver identities.
2. Start CrossFire.
3. Run `audiodg2.exe` elevated.
4. `INSERT` opens/closes the menu; `END` closes the overlay only.

Do **not** reload the driver mid-session. Closing the overlay only closes its
device handle; the kernel driver remains loaded. Features are read from `features.json`
in the process's current working directory and polled about every 500 ms; the
in-process menu also controls its own visual/feature settings.
The menu has Aim, Visuals, and Config tabs. Aim supports multi-joint selection;
one selected CrossFire semantic joint is chosen per bind activation and held for
that activation. Visual settings, hitboxes, Stream Mode, and the watermark
preference persist in `crossfire_menu.ini`; the refresh rate also persists in
`features.json`.

## Overlay surface

Discord must be running and its visible `Discord Overlay` window must overlap
the CrossFire client. Normal mode renders into the Discord child surface.
Stream Mode, when enabled, uses an owned top-level window only while that
Discord anchor is present and applies capture exclusion to the owned window,
never to Discord. If the anchor disappears, the Stream Mode window is hidden.
The Discord path includes a child-window technique and D3D/DirectComposition
attempts; source presence and a surface-init log are not proof that pixels were
visibly rendered.

The full surface-selection ladder and evidence caveats are documented in
[`docs/overlay-crossfire.md`](docs/overlay-crossfire.md).

## Player / game data

**Profile selection:** the full BR profile requires both the `crossfire.exe`
and `cshell` image sizes to match the SDK constants (`CrossfireImageSize` /
`ShellImageSize` in `offsets.h`). If only the CrossFire image matches, the
reader can use a camera-only BR profile and try to promote it later. Other
builds use the generic path.

**BR profile path:**
- Shell from `ShellPointerRva` / `ShellObjectRva` (vtable-validated).
- 31 player slots read from `shell + 0x0010`, each validated by vtable against
  `ObjectVtableRva` / `LocalObjectVtableRva`.
- Per-player fields (health, team, name, dead, charfx) resolved by decoding
  vtable getter instructions live (once per slot per vtable change).
- Camera from `CameraToWorldRva` + `ProjectionRva`.

**Data worker update rate:** controlled by `esp_hz` in `features.json`
(source default 180; checked build snapshots use 180). The worker loop sleeps
between iterations; a QPC timer enforces the configured sample rate for player
and bone reads. Aim logic runs every worker iteration.

**ESP distance:** defaults to 1,000,000 game units, above the reader's accepted
world-coordinate range. This only filters rendering; it does not control which
player slots the reader scans.

## Skeleton

Pose reading follows the supplied CrossFire BR build-5473 named-node layout:
the model provides a node list and bone names, while each object provides
matrix and active-state buffers. The reader caches semantic node mappings by
model and samples matrices in batches; world translation is `m[3]`, `m[7]`,
and `m[11]`. The 19 semantic bones and their connections are in
`src/skeleton.h`. Brief per-bone read gaps reuse the last sample for up to
120 ms; an unchanged player slot can retain its last complete snapshot for up
to 250 ms.

## `features.json`

| Key | Type | Meaning |
|-----|------|---------|
| `esp_hz` | int | Player data refresh rate (1–240; source/package default 180, menu range 10–240) |
| `vis_on` | bool | Enable visibility classification/candidate sampling; default classifier is camera x/y-frustum, not wall occlusion |
| `esp_on` | bool | ESP master switch (`esp_enabled` is accepted as a legacy key) |
| `skel_on` | bool | Skeleton lines using the named build-5473 rig |
| `aim_on` | bool | Aimbot on/off |
| `aim_vo` | bool | Aim only at players accepted by the current `Player::visible` classifier |
| `trig_on` | bool | Triggerbot on/off |
| `ov_v` | bool | ESP filter using the current `Player::visible` classifier (frustum unless another classifier is active) |
| `handle_mode` | str | Process-handle test mode (`none`, `query`, `vm_read`) |
| `debug_hud` | bool | Show per-player bone/hp/slot HUD |
| `test_cell` | str | Kickwatch cell tag logged each second |
| `is_fn_rva` | hex/int | Optional `IntersectSegment` RVA for the APC trace path; zero disables it |
| `is_iface_rva` | hex/int | Optional physics-interface address for the APC trace path; zero by default |

## Security notes

- No DLL is loaded into `crossfire.exe`; the optional APC trace path is a
  separate in-process execution mechanism and is disabled by zero RVAs in the
  checked configs.
- Driver stays loaded across matches; never execute the driver binary during a session.
- Every offset change must be live-confirmed in the log before committing.
- The source build defaults to `audiodg2.exe`; pass another filename to
  `build.bat` to choose a different output name.

## Debug / troubleshooting

- **No skeleton lines:** check `skel_on`, the Visuals → Skeleton setting, and
  the per-bone validity bits under Config → Detailed diagnostics.
- **Surface behavior:** check `surface=` in `audiosvc_diag.log`. Discord is
  required as the anchor in both normal and Stream Mode.
- **Lag / stale positions:** verify `esp_hz` in the kickstat log line and check
  which working directory supplied `features.json`.
- **Window behavior:** no `SetWinEventHook`, low-level mouse hook, or periodic
  z-order restamping is used. Geometry updates specify `SWP_NOZORDER`.
- **Resolution failure:** open **Config → Detailed diagnostics → Resolution report**. If the
  module list is empty, confirm the driver is mapped and the process is registered.
