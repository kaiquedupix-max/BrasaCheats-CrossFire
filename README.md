# BrasaCheats — CrossFire (x64)

Private, source-first Windows project containing the CrossFire external overlay, its loader, the Kdrv4-compatible driver client and driver source, the supplied SDK headers, and build-4079 signed driver artifacts.

> **Build identity is part of the interface.** The checked package expects driver build `4079`; the client must reject other builds. The currently checked optional trace configuration is off. This repository documents source and build state, not a claim of successful live operation on every CrossFire patch.

## Start here

1. [Architecture and verification](docs/architecture-guide.md) — runtime boundaries and what has/has not been verified.
2. [Build and dependencies](docs/BUILD_AND_DEPENDENCIES.md) — clean checkout build steps.
3. [Function map](docs/CODE_MAP.md) — source modules and the jobs of their main functions.
4. [Offset and SDK provenance](docs/OFFSETS_AND_SDK.md) — each offset family, evidence, and a versioned update workflow.
5. [Driver/signing inventory](docs/DRIVER_AND_SIGNING.md) — source/artifact identities and excluded signing secrets.

## Repository layout

- `crossfire_opencode/src/`: overlay, reader, ESP, input aim, menu, config, visibility, and overlay-surface implementations.
- `crossfire_opencode/sdk/`: large generated SDK/type headers for the CrossFire client build captured in the source snapshot.
- `loadercf/`: game-specific launcher, trust checks, cleanup, resource script, default feature gates, public certificate chain, and build script.
- `drivers/kdrv4-mouclass/`: current `Kdrv4Mc` driver source and build recipe.
- `driver/`: related base/legacy driver source and Visual Studio project.
- `shared/`: wire protocol and build ID shared by user-mode clients and drivers.
- `third_party/imgui/`: Dear ImGui source and upstream license.
- `Assinatura Drivers/` and `tools/loader/`: signed driver artifacts and public certificate material. Private keys/password files are deliberately not in Git.
- `artifacts/`: packaged loader built from this checkout; source remains the authoritative build input.

## What this project does

The overlay reads game state through the existing `Kdrv4Mc`/Kdrv4-family IOCTL interface, builds an in-memory `GameData` snapshot, and draws a separate ImGui overlay. It is not a game DLL. The source contains mouse input through the driver with a documented `SendInput` fallback in the current CrossFire aim module. It has no game-memory write or weapon-patch feature.

The optional visibility/APC trace path is different from ordinary external reads: the driver source contains a query path that can queue a small stub in the target process if nonzero trace addresses are provided. The checked `features.json` leaves these values zero; the path is therefore off by default and has not been validated for the current game build. Do not treat it as a proven line-of-sight result.

## Build and run summary

On Windows x64 with Visual Studio 2022 C++ tools and Windows SDK:

```bat
crossfire_opencode\build.bat
```

Build the bundled loader and its embedded overlay from repository root:

```bat
loadercf\build_loadercf.bat
```

The default outputs are `crossfire_opencode\build\audiodg2.exe` and `loadercf\build\BrasaCheats_CrossFire-v1.0.5.exe`. Full prerequisites and checks are in [the build guide](docs/BUILD_AND_DEPENDENCIES.md).

The build scripts compile user-mode components. They do not compile or sign the kernel driver. The loader expects an already available, valid, compatible build-4079 driver service. Read the driver guide before changing or installing any driver.

## Offset rule

Offsets are versioned evidence, not timeless constants. `crossfire_opencode/src/offsets.h` contains the generic profile and a size-gated BR profile. The reader validates candidates before use. Always record the exact executable/module identity and evidence source before changing a value. See [OFFSETS_AND_SDK.md](docs/OFFSETS_AND_SDK.md); the old 32-bit offsets are explicitly not applicable.

## Privacy and signing

The GitHub repository is private. Public certificate files and signed `.sys` artifacts are included because they are runtime inputs. The `.pfx` files, `KEY.txt`, machine-local agent notes, and signing utility are excluded: a private repository is still not a safe place for an exportable signing key. See [DRIVER_AND_SIGNING.md](docs/DRIVER_AND_SIGNING.md).