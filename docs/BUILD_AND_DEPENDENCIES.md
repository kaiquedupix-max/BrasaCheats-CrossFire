# CrossFire build, dependencies, and verification

## Supported build environment

- Windows 10/11 x64.
- Visual Studio 2022 with Desktop development with C++: MSVC x64 compiler/linker, Windows SDK headers/libraries, and `rc.exe`.
- Dear ImGui is vendored under `third_party/imgui/`; the selected build uses the core, Win32, DX9, and DX11 source/backends listed in the batch file.
- For a driver rebuild, install a matching Windows Driver Kit (WDK), use an elevated developer shell if required by that toolchain, and sign through a separately controlled signing process. The regular overlay/loader build does not need the WDK.
- Runtime: the matching 64-bit CrossFire client, its shell module when separate, Windows graphics libraries, and Discord with the Discord in-game overlay enabled for the normal surface path.

The project is Windows-only. The source assumes x64 pointers, Windows process/module APIs, Win32 windowing, Direct3D, WinHTTP, WIC, and kernel IOCTL interfaces.

## Build the direct overlay

Open a Visual Studio 2022 x64 Native Tools prompt, change to the repository root, then run:

```bat
crossfire_opencode\build.bat
```

Output: `crossfire_opencode\build\audiodg2.exe` (pass a different output filename as the first argument). The script uses `third_party\imgui` when present and falls back to `recon\third_party\imgui` for the original monorepo layout. In this standalone repository the first path is present.

## Build the loader package

From repository root:

```bat
loadercf\build_loadercf.bat
```

By default the script compiles the overlay from source, compiles the launcher, and embeds the overlay, feature defaults, logo/mannequin artwork, and the signed build-4079 driver resource. If a direct-build overlay exists at `crossfire_opencode\build\audiodg2.exe`, it packages that output. To choose another output name and overlay path:

```bat
loadercf\build_loadercf.bat MyCrossFireBuild.exe crossfire_opencode\build\audiodg2.exe
```

The script changes to `loadercf/` internally and restores that directory after initializing Visual Studio. Run it from the repo root so its relative paths resolve. The checked scripts use the static MSVC runtime (`/MT`) for the launcher and overlay.

## Build the driver source (optional, not part of package build)

`drivers/kdrv4-mouclass/build.bat` builds `kdrv4mc.sys` from `driver4mc.c`. It uses the WDK/kernel libraries, not just the standard Windows SDK. The generated unsigned image is **not** the signed runtime image. Do not replace a packaged signed driver with an unsigned build or relabel it as build 4079; update the version handshake and signing chain only through a controlled, independently verified release process.

## Runtime prerequisites and boundary

- The overlay client opens an existing device and checks `GET_VERSION == 4079`; it does not install a driver.
- The packaged loader's driver path is documented in `loadercf/README.md`. Do not start/replace/reload a driver while `crossfire.exe` is running.
- The normal overlay surface expects an elevated Discord process and the Discord overlay window overlapping CrossFire. `features.json` is runtime feature gating; `crossfire_menu.ini` stores menu settings.
- The loader package may need network access for its configured service endpoints and account/update checks. The external service is not built by this repository. A server being reachable is not established by a successful local compile.
- The trace/APC configuration is disabled in the checked `loadercf/features.json`; the source path is not evidence of a tested current-build visibility query.

## Verification checklist

1. Record `git rev-parse HEAD`, compiler/SDK versions, and hashes of the exact game/shell modules used for any offset work.
2. Build the direct overlay and loader from a clean checkout; preserve the full build output.
3. Confirm the loader's resource table contains the intended overlay and build-4079 driver. Verify driver signature state and SHA-256 using `docs/DRIVER_AND_SIGNING.md`.
4. At runtime, inspect the driver's `GET_VERSION`, `[DRIVER]` identity log, overlay `audiosvc_diag.log`, and `surface=` logs. A compile or surface initialization log does not prove visible rendering.
5. Test lobby/match transitions and a second match only after a non-live static check. Do not change offsets and multiple subsystems in one test.

See `crossfire_opencode/docs/architecture-guide.md` for the dated evidence boundary and detailed runtime behavior.
