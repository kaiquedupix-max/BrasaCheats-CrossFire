# CrossFire source and function map

This is a navigation guide for the current source tree. “Main functions” means externally relevant entry points and major helpers; trivial accessors, ImGui draw primitives, and standard-library calls are intentionally not repeated. The files remain the definitive source.

## Runtime flow

```text
loadercf/loadercf.cpp
  -> validates prerequisites/account/update and starts the configured driver service
  -> waits for crossfire.exe and starts the external overlay
       overlay.cpp: wWinMain / data_worker / render and window loops
       drv.cpp: open existing device, verify build, register PID, drv_read
       reader.cpp: discover globals/profile, read camera/player snapshots
       features.cpp: poll features.json
       vischeck.cpp: classify/filter visibility; optional visapc.cpp trace client
       aim.cpp: choose target and submit mouse input
       esp.cpp + menu.cpp: draw world/UI
```

The loader, overlay, and game remain separate processes. The user-mode client has no ordinary game-memory write path. The optional Kdrv4Mc trace route is a separate, disabled-by-default exception documented in the architecture guide.

## User-mode IOCTL client — `crossfire_opencode/src/drv.cpp`

| Function | Responsibility |
|---|---|
| `verify_device`, `open_path`, `open_existing_kdrv` | Open a device alias and validate the version response; enumerate compatible aliases if the preferred name is absent. |
| `ioctl_once` | Submit a fixed-size `KDRV_CMD` request and validate the returned packet/status. |
| `drv_open` / `drv_close` | Own the device handle and build identity. Opening never loads a driver. |
| `drv_register_pid` | Register the target PID with the driver before reads. |
| `drv_base`, `drv_modules`, `drv_module_base` | Query process image base and module list through the driver protocol. |
| `drv_read` | Chunk requests to the supported maximum and copy successful reply bytes to the caller. This is the only normal game-memory read primitive used by the reader. |
| `drv_find_pid` | Locate the target process by executable name using process enumeration. |
| `drv_read_u64`, `drv_read_f32`, `drv_counters_snapshot` | Typed convenience reads and diagnostic counters. |

## Reader and profile resolution — `src/reader.cpp`

- `game_connect(pid, gd)`: registers PID, gets image/module identity, chooses generic, BR camera-only, or full BR profile, and resolves/caches shell and draw-primitive globals. A profile gate is not proof that every field still matches.
- `game_read(pid, gd, head_height)`: selects the appropriate per-frame reader and publishes camera/player state to `GameData`.
- `resolve_globals`, `validate_cache`, `sweep_shell`, `sweep_drawprim`, `xref_global`, `scan_string`, `scan_leas`: discover candidate globals from a cache, engine interface string references, or validated section scans. Candidates are range/pointer/shape checked before use.
- `probe_shell`, `player_ok`, `probe_drawprim`: reject candidates with invalid pointer chains, implausible fields, vectors, matrices, or viewport dimensions.
- `read_br_frame`: full BR profile path; reads shell/player slots, camera and validated player fields, then attaches pose and match state.
- `br_resolve_field`, `br_scan_disp`, `br_validate_disp`: decode a selected virtual getter's machine instruction to identify the value displacement, then validate the value against live samples. BR getter numbers are vtable slots; they are not object byte offsets.
- `br_read_camera`, `read_camera`: copy view/projection/viewport and derive projection/FOV state.
- `bone_read_pose`, `br_read_bone_name`, `read_player_extras`: resolve named pose nodes and sample skeleton/extra state with bounded caches.
- `clear_br_match_caches`, `revalidate_br_shell_base`: invalidate state when process/match/local-player identity changes and re-check the shell.
- `scan_now`, `reader_request_scan`, `reader_run_scan`: optional diagnostics and on-demand re-resolution; `reader_scan_busy`, `reader_scan_copy`, `reader_current_hp_verified` expose status to the menu.
- `read_sections`, `pe_size_of_image`, `find_sec`, `sec_is_*`: parse the remote PE header/section characteristics using `drv_read`; section metadata constrains scanners.

The tiny `rd_i32`, `rd_u32`, `rd_u64`, `rd_f32`, `plausible_ptr`, and `pos_ok` helpers perform safe decoding and plausibility checks; they do not establish provenance for an offset.

## State/config — `src/features.cpp`

`features_load`/`features_poll` parse `features.json` from the process working directory and apply conservative defaults/ranges; the small `json_bool`, `json_int`, `json_uint64_hex`, and `json_string` helpers read individual fields. `features_save_esp_hz` persists the menu's refresh-rate change. `features_handle_mode_rights` selects diagnostic handle rights. The JSON gates are separate from settings in `crossfire_menu.ini`.

## Visibility — `src/vischeck.cpp`, `src/visapc.cpp`

- `vis_camera_frustum` and `clip_in_view`: camera-space projection/on-screen test only; it is not wall occlusion or line of sight.
- `vis_update`: applies the configured classifier and updates per-player flags; `sample_candidates`/`auto_truth` are diagnostic correlation logic, not ground-truth labeling.
- `visapc_open`, `visapc_query`, `visapc_close`: optional IOCTL request client. It returns an error when unavailable/disabled and depends on engine addresses/packet semantics that are not verified for the current build. `vis_apc_err` surfaces failures. Defaults are zero/off.

## Aim/input — `src/aim.cpp`

`aim_input_init` selects the available mouse input path; `mouse_move` and `mouse_button` send movement/button events; `aim_run` performs bind/activation, target filtering, hitbox selection and movement calculation; `pick_target`, `choose_hitbox`, and `key_is_down` implement those substeps. `aim_release` releases held state; `aim_sendinput_total` reports telemetry. Current source contains the driver path and a SendInput fallback; see exact runtime logs rather than assuming which path was selected.

## Rendering and configuration

- `src/esp.cpp`: `esp_draw_frame` renders player boxes/labels/skeletons; `draw_skeleton`, `draw_bone_labels`, `player_color`, and `skeleton_color` handle individual visuals; `esp_draw_target_line` draws the target line. Projection is based on the current `GameData` camera snapshot.
- `src/menu.cpp`: `menu_load_config`/`menu_save_config` persist profiles; `menu_draw` dispatches tabs; `aim_tab`, `visuals_tab`, `config_tab` build controls; `draw_joint_picker` maps semantic joints to a selection; `load_texture_file`/`decode_png` load UI assets; avatar functions download/cache the account image with bounded HTTP behavior.
- `src/skeleton.h`: semantic bone names and connections. The names/topology describe the mapped rig; they are not independent proof of a current client layout.

## Window/render lifecycle — `src/overlay.cpp`, `src/overlay/`

`wWinMain` owns startup/shutdown. `data_worker` refreshes PID/profile/snapshots and runs feature logic; `render_frame` consumes a frame snapshot; `process_keys` handles menu/exit shortcuts; `init_surface` and `switch_surface_mode` choose the active surface; `update_game_window`/`update_stream_anchor` synchronize geometry; `cleanup` releases handles, worker state, device/surface resources.

`IOverlaySurface` is the renderer contract. `DiscordOverlaySurface` tries the documented Discord child/top-level/CEF/D3D fallback ladder. `OwnWindowSurface` is a separate Stream Mode surface, gated by its Discord anchor. `OverlayStateMachine` makes Searching/Attached/Suspended/Detached/GameExited transitions explicit. `InputCapture` owns menu hit-testing/cursor state. Those implementations are not interchangeable with a game-process hook.

## Loader/trust/cleanup — `loadercf/`

- `loadercf.cpp`: GUI and state machine; account/status/version requests; prerequisite checks; service/device build checks; payload extraction; process monitoring and game launch. See `loadercf/README.md` for the actual state sequence and paths.
- `trust.cpp`: load public certificate resources, install/check trust material, verify the driver file with WinVerifyTrust and expected signer/hash data, remove owned trust entries when cleanup calls for it. `trust.h` is the narrow API.
- `cleanup.cpp`: removes only known package files/state; it does not prove every OS trace is erased.
- `loadercf.rc`: resource IDs and source paths used by the packaged build.

## Kernel sources

- `drivers/kdrv4-mouclass/driver4mc.c`: Kdrv4-compatible protocol plus MouClass input/diagnostics and optional trace implementation. `shared/kdrv_shared.h` and `shared/kdrv4mc_shared.h` define the user/kernel packet contract.
- `driver/driver.c`: base generation corresponding to a separate signed driver lineage; it is not the source selected by the current CrossFire packaged-loader script.

Do not infer that a function is runtime-active merely because it compiles. The architecture guide explicitly separates source-confirmed, historical log-observed, and unverified behavior.