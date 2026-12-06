# Brasa Cheats — CrossFire Loader

`loadercf/` is the CrossFire GUI front-end. It owns login, status/update
checks, the driver gate, game launch, and the post-game driver lifecycle. Its
status and update checks use the CrossFire-specific `/api/cf/status` and
`/api/cf/version` endpoints, so RobRun maintenance and releases do not affect
CrossFire. The loading model is the signed `nvvhci` service; `kdmapper` is not
used by the load path.

The custom menu uses `Insert`; this is separate from Discord's own overlay
shortcut. Use the loader's bundled overlay build rather than launching the
standalone overlay when testing the package.

Publish a release from BrasaKeys Admin → System by selecting **CrossFire** and
uploading the versioned `.exe`; this does not require putting RobRun into
maintenance. The first loader using the CrossFire-specific update endpoint
must be distributed manually; later CrossFire releases can use its update
channel.

## Components

| Part | Role |
|------|------|
| `loadercf/loadercf.cpp` | Borderless ImGui loader: startup check, CrossFire account registration/login, prerequisites, driver start, game wait, tray residency, residual warning |
| `loadercf/build_loadercf.bat` | Builds overlay + loader, embeds assets, outputs `build\BrasaCheats_CrossFire-v1.0.5.exe` by default |
| `drivers/kdrv4-mouclass/driver4mc.c` | Driver source, build ID `4079` from `shared/kdrv_shared.h` |
| Signed `nvvhci.sys` | Embedded build 4079 from `tools/loader/nvvhci.sys`; installed as the `nvvhci` SCM service when repair is needed |
| `crossfire_opencode/` | Overlay: ESP, skeleton, vischeck, aimbot, menu, Discord surface |

The loader does not map the driver. With CrossFire closed, it can install the
embedded signed driver or repair a responding stale build: it stops the
registered `nvvhci` service, checks that the device has unloaded, stages and
signature-verifies the embedded file, then atomically replaces the on-disk
driver. It starts the service and requires `GET_VERSION.build_id == 4079`
before waiting for the game. An unknown or still-active provider is refused.

## Build and signing

`build_loadercf.bat` (VS 2022 x64) embeds the signed build-4079
`tools/loader/nvvhci.sys` resource and produces:

```text
build\BrasaCheats_CrossFire-v1.0.5.exe
```

Pass another filename to `build_loadercf.bat` to choose a different output
name. When present, `crossfire_opencode/build/audiodg2.exe` is packaged as the
overlay payload by default, keeping the loader's overlay identical to the
known-good standalone build. An optional second argument selects another
prebuilt payload:

```bat
build_loadercf.bat BrasaCheats_CrossFire-v1.0.5-overlayfix.exe ..\crossfire_opencode\build\audiodg2.exe
```

If that default payload is absent and no second argument is supplied, the
script builds the overlay from `crossfire_opencode/src`.

The release loader enables whole-program optimization, Control Flow Guard,
ASLR, high-entropy ASLR, and DEP, and emits no PDB. The resource is checked
with `WinVerifyTrust` before it can replace the installed file. The loader does
not build, embed, or invoke kdmapper or an unsigned driver.

Signing is handled outside this source snapshot. No certificate, private key,
password, or signing tool is included. Verify any release signature with
`Get-AuthenticodeSignature` before distribution. The loader and overlay use the
static MSVC runtime; the EXE extracts the overlay,
`features.json`, `manequin.png`, and `brasa_logo.png` to
`%LOCALAPPDATA%\BrasaCheats\CrossFire` on first run.

## Overlay UI

The overlay (Insert toggles it, End unloads it) is Portuguese and has three
tabs:

| Tab | Contents |
|-----|----------|
| `MIRA` | Aim activation, activation key, toggle mode, FOV radius/circle, smoothing, max step, target priority, auto fire, aim line, and clickable mannequin hitbox picker |
| `VISUAL` | Vertically arranged ESP controls, font/size and per-label colors, plus a draggable mannequin preview for name, team/distance, and weapon-label placement |
| `CONFIG` | Discord account/avatar, concise match state, stream mode, watermark, save/load, and `Descarregar overlay` |

- `Suavizacao` 0 aims instantly, 1 is the slowest, smoothest approach; the
  stored value is inverted into the movement gain.
- The mannequin and logo are PNGs decoded with WIC on the surface's D3D11
  device. On the D3D9 fallback rung, or if the PNGs are missing, the menu draws
  the vector figure instead.
- The overlay reads the fourth line of `%TEMP%\brasa_user.dat` as the Discord
  avatar URL, downloads it asynchronously with bounded WinHTTP timeouts and a
  4 MiB response cap, then decodes it through WIC.
- ESP font, size, label colors, and mannequin-relative label offsets persist
  with the other visual settings. Weapon text is drawn only when a verified
  CrossFire weapon name is available; the current reader does not yet populate
  one.
- Menu settings persist in
  `%LOCALAPPDATA%\BrasaCheats\CrossFire\crossfire_menu.ini`
  (`Aim`, `Visuals`, and `Config` sections).


## Startup flow

1. Elevation check. The manifest requests administrator; without it the loader
   exits.
2. Single-instance mutex (`Local\BrasaCheatsCrossFireLoader`). A second manual
   launch is refused; a second `--after-boot` launch exits silently.
3. Elevated Discord is required for a normal launch. It is not required for
   `--after-boot`, the residual warning, or the game-already-running view.
4. CrossFire registration requires a CrossFire license key, Discord ID, and
   password through `/api/cf/register`; login uses `/api/cf/login`. These routes
   and credentials are isolated from RobRun's key and login routes.
5. The prerequisites screen only gates on CrossFire being closed. The loader
   does not require disabling Windows Defender, HVCI, or VBS.
6. `INICIAR` performs the status check, then `S_INIT`:
   - if the device answers with build `4079`, it must also belong to a running
     `nvvhci` service;
   - if a valid old build answers, stop its registered service, verify that
     the device unloaded, replace it with the signed embedded build 4079, then
     start and verify the service;
   - if the service is absent, install the signed embedded build and create the
     service; signature, stop, write, or start failures are reported. There is
     no mapper fallback.
7. The loader waits for `crossfire.exe`, launches the overlay, hides to the
   tray, and stays resident.

If `crossfire.exe` is already running at launch, or appears during setup, the
loader shows a status/residual view. It does not install, remap, or reload the
driver while the game is running.

## Post-reboot verification

`RunOnce` is armed only when an install path genuinely requires a reboot.
With the signed `nvvhci` service, a normal install needs no reboot, so this
message is dormant unless a reboot is actually requested. When armed, it
writes:

```text
HKCU\Software\Microsoft\Windows\CurrentVersion\RunOnce
  BrasaCrossFireAfterBoot = "<exe>" --after-boot
```

`--after-boot`:

1. consumes and deletes the RunOnce value immediately, so it never stacks;
2. waits 6 seconds;
3. verifies the `nvvhci` service, opening `\\.\Kdrv4Mc`, and build `4079`;
4. shows **"Driver pronto. Inicie o CrossFire."** with `JOGAR` when all pass;
5. shows the repair view with each failing line in red when any check fails.

The message appears once and only for a reboot the install actually requested.

## Game exit and residual state

While CrossFire runs, the loader stays resident with a tray icon and polls every
2 seconds by `crossfire.exe` PID, process handle, and window.

When the game exits (normal close or crash):

- the loader signals the overlay to stop;
- if no `crossfire.exe` remains, it attempts `sc stop nvvhci` exactly once;
- it logs `stop_result=ok|failed|not_attempted`;
- it re-opens the device and reports whether the expected driver answers its
  version check. A failed check is not proof that the service or driver file
  was deleted;
- the residual screen recommends restarting Windows before launching another
  game and notes that the service and driver file may remain installed;
- on final launcher shutdown, it reports whether the known temporary overlay
  files were removed. This does not claim that every system trace was erased;
- if the driver still responds, the screen offers
  `Reiniciar agora` and `Manter carregado`.

`Reiniciar agora` switches `nvvhci` to `SERVICE_DEMAND_START` before rebooting,
because a SYSTEM_START service would just reload the driver at boot. `Manter
carregado` clears the residual marker and resumes auth/play using the driver
that is already loaded.

The loader and overlay remain ordinary visible processes; they do not hide from
Task Manager or attempt to conceal process entries.

On final launcher shutdown, the current cleanup path attempts to stop the
`nvvhci` service, delete the service registration, and remove
`%SystemRoot%\System32\drivers\nvvhci.sys`. If the driver file cannot be deleted,
the loader schedules it for deletion at reboot. On the next launch, the loader
can restore the file and service from the embedded, signature-verified build
4079, provided the device is no longer active and Windows accepts its
signature.

A `residual_pending.txt` marker is armed as soon as the driver is confirmed
loaded. If the loader is killed during play, the next start checks the device
without requiring Discord and shows the residual warning.

## Uninstall

```text
BrasaCheats_CrossFire.exe --uninstall
```

Clears the RunOnce value, the reboot/residual markers, and signals a resident
instance to remove its tray icon and exit. It does not unload the driver; the
confirmation text says so.

## Logs and state

| Path | Contents |
|------|----------|
| `%LOCALAPPDATA%\BrasaCheats\loadercf_driver.log` | Driver, lifecycle, stop results, RunOnce events |
| `%LOCALAPPDATA%\BrasaCheats\reboot_pending.txt` | Reboot requested by install |
| `%LOCALAPPDATA%\BrasaCheats\residual_pending.txt` | Driver may still be loaded |
| `%LOCALAPPDATA%\BrasaCheats\CrossFire\` | Extracted overlay, `features.json`, `manequin.png`, `brasa_logo.png`, `crossfire_menu.ini` |
| `%LOCALAPPDATA%\BrasaCheats\tsa\` | Local RFC 3161 responder used only for signing |

## Hard constraints

- Never map, remap, or reload the driver while `crossfire.exe` is running.
- One variable per test; rebuild and re-sign after driver changes.
- `WH_MOUSE_LL`, `SetForegroundWindow`, `AttachThreadInput`, and
  `SetWindowPos(HWND_TOPMOST)` stay out of `src/`.
- Do not claim the machine is clean unless the device actually stopped
  answering.
- CrossFire keys are stored separately from RobRun keys. A loader can only
  authenticate against its own game's key table.
