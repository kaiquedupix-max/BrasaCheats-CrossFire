# Visibility candidate analysis

## Runtime behavior

The default production classifier uses the local camera matrices: at least one
of the player's head, origin, or feet points must have positive clip `w` and
normalized device `x/y` inside `[-1, 1]`. The source also contains a candidate
byte correlator and an optional APC trace path; neither should be confused with
a proven wall-visibility result.

This is an on-screen camera test, not line-of-sight visibility. It does not
check walls, BSP/PVS, collision, or occlusion, and it does not constrain NDC
depth. Legacy names such as `Player::visible`, `vis_on`, and `visible_only`
should not be read as proof of wall visibility.

## Optional APC trace path

The current source also contains an optional `IntersectSegment` path:

- `overlay.cpp` passes `crossfire.exe` base + `is_fn_rva`, plus
  `is_iface_rva`, to `vis_update()`.
- `vis_update()` enables APC queries when the function address is nonzero and
  the Kdrv4Mc handle is open. It schedules at most one non-local player per
  call, using a segment from `local.pos` to `target.head`. The interface address
  is passed through as configured and is not independently validated there.
- `visapc.cpp` sends a 56-byte `KDRV4MC_TRACE_PKT` through
  `IOCTL_KDRV4MC_TRACE`; the driver constructs the query and queues its stub
  through a user APC.
- The user-mode caller interprets the returned byte as `1 = visible`,
  `0 = blocked`. That meaning, the query layout, selected function/interface
  addresses, and in-game wall behavior have not been validated in this pass.

Both checked configs (`crossfire_opencode/build/features.json` and
`crossfire_opencode/build2/features.json`) omit `is_fn_rva` and
`is_iface_rva`; `features.cpp` defaults each to zero. Therefore this APC path is
dormant in those configurations. The retained logs reviewed here contain no
`[VisApc]` or `[KDRV4MC:TRACE]` entries.

## Specialist geometry-based visibility

The specialist describes a different backend using `cf_visibility::Loader`
and `cf_visibility::World`: load map geometry and ray-test the local-to-player
segment. A geometry hit means invisible; an unobstructed segment means visible.
Smoke is not represented by this geometry test and therefore does not make a
player invisible.

Those class declarations, implementations, method signatures, and map-loading
contract are not present in this workspace or the supplied files. This backend
has **not** been integrated. When neither an accepted candidate byte nor an
active APC trace is available, the classifier falls back to the frustum test.
Do not interpret the existing `visible_only` toggle as wall or smoke
visibility.

The Visuals tab's visible/invisible color pickers use the current `Player::visible`
classifier state, and do not add an occlusion test. The skeleton has separate
enemy/team colors, and teammate ESP can be hidden independently.

## Candidate correlator

When visibility is enabled, `vischeck.cpp` samples the eight historical candidate bytes at
`CharFX + 0x1D0CC .. +0x1D0D3` and compares them with an automatically derived
truth:

```
truth = distance < 200
     && angle to camera forward <= 35 degrees
     && at least 40 units from the local body
     && inside the camera x/y frustum
```

This “truth” is a heuristic screen/distance/angle classifier, not independent
ground-truth labels for line of sight. Samples are taken at 20 Hz while
in-game. After at least 200 samples, the
correlator writes a ranked table to `docs/vischeck-auto.txt`:

```
# rank  charfx+off  value  pos_match  neg_match  both   verdict
```

For each byte it finds the value that maximizes the weaker of the two rates
(true-positive over truth-positive samples and true-negative over
truth-negative samples). A field ships only when that weaker rate is ≥95%.

## Shipping gate

- `g_verified` is set only when the best field reaches ≥95% in both directions.
- Otherwise the report says `UNVERIFIED` and no candidate byte is used.
- If the candidate byte is not accepted, and the optional APC path is inactive,
  production visibility stays on the camera x/y frustum.

The result is also appended to `audiosvc_diag.log` as
`[Vis] correlation samples=... best=... SHIPPED|UNVERIFIED`.

## Manual-label probe

`crossfire_opencode/probe_visibility.cpp` remains available as a read-only
probe (`crossfire_opencode/build_probes.bat`). It records operator labels and
candidate-byte values without accepting either candidate:

```bat
crossfire_opencode\build\probe_visibility.exe visibility_labels.csv <pid>
```

Labels: `v` clear, `o` occluded, `f` outside viewport, `u` uncertain, `s` skip,
`q` quit.

## Dataset and validation status

No labeled dataset or generated `vischeck-auto.txt` result was present in the
workspace checked for this guide. The automatic correlation has not been
confirmed against the current game build, so the candidate remains
`UNVERIFIED`. A future candidate requires the automatic correlator or
independent manual labels to clear the 95% both-direction gate. Even that
automatic gate is agreement with its heuristic, not proof of wall occlusion.
