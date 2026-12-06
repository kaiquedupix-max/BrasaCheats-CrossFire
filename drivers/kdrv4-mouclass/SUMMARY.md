# kdrv4-mouclass — build & status summary

## Files

| File | Purpose |
|------|---------|
| `driver4mc.c` | Fork of driver/driver.c. Identical IOCTLs + two new ones. |
| `build.bat` | Kernel-mode compile: cl + link → x64/Release/kdrv4mc.sys |
| `SUMMARY.md` | This file |
| `../../shared/kdrv4mc_shared.h` | New IOCTL codes and structs (shared with test harness) |
| `../../docs/driver-fork.md` | Full design and usage documentation |
| `../../tools/load_mc.bat` | Maps kdrv4mc.sys via kdmapper |
| `../../tools/kdrv_mc_test/` | Test harness (C, user mode) |

## Changes vs base driver (driver/driver.c)

- Device: `\Device\Kdrv4Mc` (static) instead of `\Device\Kdrv4_<BUILD_ID_HEX>`
- Symlink: `\DosDevices\Kdrv4Mc` instead of `\??\Kdrv4` + `\??\NtPort`
- IoCreateDriver: `\Driver\Kdrv4Mc`
- `KdrvFormatDeviceName` removed (static name, no hex suffix)
- Added: MouClass injection subsystem (`KdrvMcFindService`, `KdrvMcEnsureInit`)
- Added: 64 KB ring buffer (`KdrvMcRingLog`, `g_ring_buf`)
- Added: `IOCTL_KDRV4MC_INJECT` (0x222020)
- Added: `IOCTL_KDRV4MC_RING_DUMP` (0x222024)
- All existing IOCTL codes unchanged (static_asserts verify this)

## Build

```bat
cd drivers\kdrv4-mouclass
build.bat
```

## Verification

```bat
tools\load_mc.bat
tools\kdrv_mc_test\kdrv_mc_test.exe --ping
tools\kdrv_mc_test\kdrv_mc_test.exe --ring
tools\kdrv_mc_test\kdrv_mc_test.exe --move 10 0
tools\kdrv_mc_test\kdrv_mc_test.exe --soak 1000
```
