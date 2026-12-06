# CrossFire offsets and SDK provenance

## Scope and version boundaries

CrossFire here is an x64 native client/shell layout, not an IL2CPP title. `global-metadata.dat`, Il2CppDumper, and an IL2CPP metadata version are not inputs to this CrossFire reader. The runtime reader uses the game's PE image/module metadata, source SDK/type layouts, engine interface strings, and live structural validation.

There are multiple profiles in `crossfire_opencode/src/offsets.h`. Never mix them:

1. **Generic x64 profile** (`offsets::shell`, `player`, `object`, `charfx`, `drawprim`): direct byte offsets associated in the header with a public CrossFire x64 DMA class dump and cross-checks against DUMPARAM output.
2. **BR SDK profile** (`offsets::sdk_br`): addresses/structures from a separate live BR SDK dump. Activation is gated by both CrossFire and shell `SizeOfImage` values. BR player fields are resolved via virtual getter slots/instruction decoding, not by reusing the generic `pPlayer` offsets.
3. **Runtime-resolved globals**: `reader.cpp` discovers `IClientShell.Default` and `ILTDrawPrim.Default` string references and decodes RIP-relative `lea` targets, or uses validated cached/swept candidates. These are not fixed global addresses.
4. **Optional APC/visibility addresses**: `is_fn_rva` and `is_iface_rva` are config fields. The checked config sets them to zero. No current-build values or validated query semantics are supplied here.

The tracked `docs/cf_sdk.hpp` is a small retained type/layout reference, not the complete original SDK dump. This repository does not include the raw `CShell_x64_dumped.dll` mentioned in earlier investigation notes, so an independent full re-derivation of every value is not possible from this checkout alone.

## Values and meaning

The current values are in `crossfire_opencode/src/offsets.h`. A few anchors, to make the source easier to audit:

| Family | Value(s) | Source interpretation |
|---|---:|---|
| Generic shell | slots `+0x10`; camera `+0x40`; local ID `+0x4DC`; in-game `+0x4F4` | Direct fields in the generic `LTClientShell` layout. |
| Generic player | object `+0x08`; client ID `+0x10`; team `+0x11`; health `+0x4C` | Generic `pPlayer` layout only. |
| Generic object | feet `+0x08`; head `+0x14`; absolute position `+0x1BC`; bone pointer `+0x2978` | Generic engine object layout. |
| Generic draw primitive | view `+0x2C70`; projection `+0x2CB0`; viewport `+0x2CF0` | Matrix/viewport members on the renderer object. |
| BR build gate | game image `0x041D5000`; shell image `0x0A753000` | Exact image-size selectors, not proof that all fields match. |
| BR globals | shell pointer RVA `0x05450040`; fallback `0x05B1EF20`; camera/projection RVAs `0x011C9F5C`/`0x011CA01C` | Module-relative addresses in the recorded BR SDK build. |
| BR object/skeleton | object position `+0x240`; model `+0x17A0`; pose cache `+0x29E0`; named-node data | Build-5473 named-node layout documented in source and the retained `cf_sdk.hpp`. |
| BR virtual getter slots | object 4, name 5, health 23, current-health candidate 57, client ID 69, team 100 | Vtable slot indices. Reader decodes/validates the getter body; these are not byte offsets. |

The full table and comments in `offsets.h` are authoritative. In particular, old 32-bit values such as `CPlayerClnt +0x3CC/+0x3E0` are explicitly not valid x64 offsets.

## How to obtain a new build's evidence

You need a lawful, exact client build and the matching shell module; an old dump is not enough. Keep the binaries local if redistribution is not permitted.

1. **Fingerprint first.** Record game version, file names, SHA-256, PE timestamp, machine type, and `SizeOfImage` for `crossfire.exe` and the shell module. Keep the module base separate from an RVA. A change in identity invalidates old offsets until revalidated.
2. **Obtain the layout source.** Prefer matching symbols or a version-matched SDK/class dump. If using static analysis, parse the x64 PE and inspect class layouts and references in a disassembler. Record the exact source file, build, type/member, and evidence page/function for each value.
3. **Resolve globals as RVAs.** Locate the engine registration strings used by the project (`IClientShell.Default`, `ILTDrawPrim.Default`) in the matching module. Follow code references. For a RIP-relative instruction, compute `target = address_of_next_instruction + sign_extended_disp32`; then record `RVA = target - module_base`. Verify the decoded instruction length and target module/section. Do not store a runtime VA as a cross-run offset.
4. **Resolve structure members.** Use the matching class layout/declaration or inspect the accessor's field access. For getter-backed fields, identify the vtable slot and decode the current function body; do not translate a slot number into a byte offset. Cross-check the returned value's type/range and behavior against more than one known state.
5. **Validate the camera independently.** Confirm all matrix entries are finite, the perspective markers and matrix convention are plausible, and the viewport matches the active render target. This is the purpose of `probe_drawprim` and the BR camera checks; a single visually plausible float is not proof.
6. **Validate player structures independently.** Require aligned/canonical pointers, sane player/team/health ranges, plausible world coordinates, and consistent feet/head/object relationships. Compare more than one slot and both lobby/match state where the profile uses them.
7. **Version-gate changes.** Add the new build identity/profile rather than silently replacing a known profile. Make the profile selector require the right module identity, update offsets in one isolated change, rebuild, and inspect detailed reader diagnostics. Leave unrelated source alone.
8. **Capture evidence.** Store hashes, SDK/dump source/version, member names, RVAs/offsets, static-analysis screenshots or notes, observed ranges, validation logs, build command, and test result in a dated document. Mark each item `confirmed`, `candidate`, or `unverified`.

## SDK/dump requirements

For a new source SDK, the minimum inputs are the exact x64 `crossfire.exe` and matching `CShell_x64.dll` (or the module into which the shell is linked), a compatible dumper/type source or disassembler, the current `offsets.h`, and runtime logs from the same build. Record whether the client is BR or generic and retain the actual module image sizes/hashes.

The scripts in this repository are diagnostic/build helpers; they are not a substitute for the missing game binaries or a reproducible complete SDK dumper. `crossfire_opencode/sdk/` contains generated headers but does not establish which local binary produced each line. Do not regenerate or publish a game dump unless you have rights to the input and output.

## Maintenance rules

- Never copy offsets from another architecture, regional executable, patch, or shell module without evidence.
- Never update an offset merely because a pointer “looks valid.” Follow the owning object/class and validate semantics.
- A size match is only a coarse profile gate; hashes/build identity and live structural checks matter.
- Keep candidate visibility/APC RVAs disabled until their call signature, interface, ray endpoints, and return meaning have been independently verified for the exact game build. Current frustum testing is only on-screen classification, not walls/occlusion.
- Keep every offset's provenance adjacent to the value or in a dated table; stale comments must be corrected when the source changes.

For the current profile-specific caveats and exact last-verification date, see `crossfire_opencode/docs/architecture-guide.md`.