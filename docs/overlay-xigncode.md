# InputCapture × XignCode — bisect matrix

XignCode3 scans for "disallowed programs" that manipulate input focus.
The aggressive calls that triggered the kick were added with the cursor-freeze fix.
This doc records which call caused the kick and what the safe default is.

## Passive mode (default — no flags)

| Feature | API called | Default |
|---------|-----------|---------|
| Exstyle removal | `SetWindowLongPtrW`, `SetWindowPos(FRAMECHANGED)` | **ON** |
| Raw input | `RegisterRawInputDevices(RIDEV_INPUTSINK)` | **ON** |
| SetForegroundWindow | `SetForegroundWindow` + `AttachThreadInput` trick | **OFF** |
| SetCapture | `SetCapture` / `ReleaseCapture` | **OFF** |
| ClipCursor | `ClipCursor(nullptr)` every frame | **OFF** |
| ShowCursor | `ShowCursor(TRUE/FALSE)` balance | **OFF** |

Passive mode survives XignCode: only exstyle and RIDEV_INPUTSINK are called.
The software cursor moves via raw input deltas; clicks reach the overlay through
the removed WS_EX_TRANSPARENT flag; no focus or capture is taken from the game.

## Bisect flags

Pass any combination on the command line to disable individual features:

| Flag | Disables | Test purpose |
|------|---------|--------------|
| `--no-rawinput` | `RIDEV_INPUTSINK` registration | cursor moves without raw input? |
| `--no-style` | WS_EX_TRANSPARENT removal | can clicks reach overlay w/o exstyle change? |
| `--no-capture` | `SetCapture`/`ReleaseCapture` | (passive default — already off) |
| `--no-clip` | `ClipCursor(nullptr)` calls | (passive default — already off) |
| `--no-foreground` | `SetForegroundWindow` | (passive default — already off) |
| `--no-showcursor` | `ShowCursor` balance | (passive default — already off) |

Opt-in flags to test aggressive features:

| Flag | Enables |
|------|---------|
| `--allow-foreground` | `SetForegroundWindow` when fg ≠ game |
| `--showcursor` | `ShowCursor(TRUE/FALSE)` balance |

## Bisect procedure

Start from passive (no flags). Open/close menu 20× — no kick.
Add one aggressive feature at a time:

```
BrasaCheats_CF_v4.exe --allow-foreground       # test: does SetFGW trigger kick?
BrasaCheats_CF_v4.exe --showcursor             # test: does ShowCursor trigger kick?
BrasaCheats_CF_v4.exe --no-rawinput            # test: does removing RIDEV fix anything?
```

## Results (fill as you test)

| Flags used | Kick? | Notes |
|-----------|-------|-------|
| (none — passive) | — | baseline |
| `--allow-foreground` | — | |
| `--showcursor` | — | |
| `--no-style` | — | |
| `--no-rawinput` | — | |

## Log fields (cf_opencode.log on each INSERT)

```
[IC] menu_open: fg=0x... cap=0x... clip=(l,t,r,b) integrity=our:3 game:3 flags=[no_cap no_clip no_fg no_sc ] overlay=0x... game=0x...
```

- `fg` — foreground HWND at the moment INSERT is pressed
- `cap` — current SetCapture owner (0 = none)
- `clip` — current ClipCursor rect (0,0,0,0 = no clip)
- `integrity` — 2=medium, 3=high, 4=system (ours should be ≥ game's)
- `flags` — active flag set for this run

## Why RIDEV_INPUTSINK is safe

`RIDEV_INPUTSINK` is a standard Windows API for accessibility and media apps.
It does not capture focus, does not clip the cursor, and does not appear on
XignCode's known-bad list. It delivers raw mouse deltas regardless of which
window has focus — which is exactly what we need when CrossFire holds the
foreground lock.
