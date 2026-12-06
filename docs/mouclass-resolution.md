# MouClass Resolution — kdrv4mc.sys

## Problem

`MouseClassServiceCallback` is not exported by ntoskrnl and cannot be found via
`MmGetSystemRoutineAddress`. It lives inside `mouclass.sys` and is wired to the
port driver (mouhid / i8042prt) during mouse enumeration via
`IOCTL_INTERNAL_MOUSE_CONNECT`.

## CONNECT_DATA layout (x64, port driver DeviceExtension)

```
+0x00  PDEVICE_OBJECT  ClassDeviceObject   (8 bytes)
+0x08  PVOID           ClassService        (8 bytes) ← MouseClassServiceCallback
       ---- optional extended fields (mouhid internal layout) ----
+0x10  USHORT          MouseIdentifier     (may be ULONG on some builds)
+0x12  USHORT          NumberOfButtons
+0x14  USHORT          (second field — layout varies; we read nBtn at +0x14)
+0x16  USHORT          SampleRate
+0x20  USHORT          UnitId
```

The public `CONNECT_DATA` struct in ntddmou.h contains only the first 16 bytes.
The extended fields are internal to the port driver and their exact offsets vary.
We read them opportunistically and treat them as optional validation hints.

## Why the previous approach failed

The earlier scan checked `slot[0] == (ULONG_PTR)mcDev` — an exact pointer match
against devices returned by `IoEnumerateDeviceObjectList(\Driver\MouClass)`.

mouclass creates **two categories** of device objects:

1. **Control devices** (`\Device\PointerClass0`, etc.) — visible in
   `IoEnumerateDeviceObjectList`, opened by user-mode callers.
2. **Class connection devices** — created when mouclass attaches to a port device
   stack in response to PnP AddDevice. These may **not** appear in the driver's
   main device list when enumerated at the time of the first inject IOCTL.

The ClassDeviceObject stored in CONNECT_DATA is of type (2), so the pointer match
against the enumerated set always missed it.

## Fix: validate by DriverObject ownership

Instead of exact pointer match, the scan now validates:

```
candidate->DeviceType == FILE_DEVICE_MOUSE (0x0F)
candidate->DriverObject == mouDrv           ← mouDrv held referenced during scan
```

`mouDrv` is obtained via `ObReferenceObjectByName(L"\\Driver\\MouClass")` and kept
alive throughout the scan. Any device object with these two properties is owned by
mouclass, regardless of whether it appears in `IoEnumerateDeviceObjectList`.

## Scan algorithm

```
1. ObReferenceObjectByName(\Driver\MouClass) → mouDrv  [keep referenced]
2. Record mcBase = mouDrv->DriverStart, mcSize = mouDrv->DriverSize
3. IoEnumerateDeviceObjectList(mouDrv, mcDevList, ...)
4. For each mcDev in mcDevList:
     lower = IoGetLowerDeviceObject(mcDev)      ← step into port device
     for depth 0..4:
       scan ext = lower->DeviceExtension [0..0x1000) step sizeof(ULONG_PTR):
         slot[0]: non-null, 8-aligned, DeviceType==FILE_DEVICE_MOUSE,
                  DriverObject==mouDrv           ← THE FIX
         slot[1]: mcBase < svc < mcBase+mcSize   ← ClassService in mouclass image
         [opt] nBtn at off+0x14: 0 or 1..32
         [opt] sr   at off+0x16: 0 or 1..1000
         [opt] unitId at off+0x20: < 32
       if match:
         ObReferenceObject(candidate)            ← hold ClassDeviceObject
         ObReferenceObject(lower)                ← hold port device
         cache {g_mc_device, g_mc_port_dev, g_mc_service, g_mc_unit_id}
         return STATUS_SUCCESS
       else:
         ring ERROR entry with drvHash + depth
       lower = IoGetLowerDeviceObject(lower)     ← go deeper
5. Deref all mcDevList entries, deref mouDrv
```

## Ring diagnostics

| Entry | type | status | x | y |
|-------|------|--------|---|---|
| SCAN[0] | SCAN | devCount | mcBase low32 | mcSize |
| per-hop miss | ERROR | STATUS_NOT_FOUND | drvHash (4 chars of stem) | depth |
| on success | SCAN | offset in ext | depth \| drvHash<<8 | svc_low16 \| unitId<<16 |
| final | INIT | result code | 0 | 0 |

**drvHash**: first 4 chars of driver name stem (after `\Driver\`), big-endian byte
packed. For `\Driver\mouhid`: `m=0x6D o=0x6F u=0x75 h=0x68` → `0x6D6F7568`.

## Lifetime management

- `g_mc_device` (ClassDeviceObject): `ObReferenceObject` on scan success,
  `ObDereferenceObject` in `DriverUnloadDummy`.
- `g_mc_port_dev` (port device): same. Prevents the port driver's DeviceExtension
  from being freed while the driver is loaded. Does not prevent PnP removal of the
  physical device, but the referenced object structure stays valid.
- `g_mc_service`: pointer into mouclass `.text` — mouclass is a system driver and
  is never unloaded, so this pointer is stable for the driver's lifetime.

## Hot-plug

`KdrvMcEnsureInit` only sets `g_mc_init_done = 1` on success. On failure it leaves
`g_mc_init_done = 0`, so the next inject IOCTL retries the scan. This handles
late-loading and device re-attachment without explicit hot-plug detection.

## Test sequence (after reboot)

```
kdrv_mc_test --ping
load_mc.bat
kdrv_mc_test --ring           # should show SCAN[0] with devCount>=1
kdrv_mc_test --move 10 1      # mouse should move; ring shows INJECT
kdrv_mc_test --move 400 20
kdrv_mc_test --injected 5 5   # confirms ring entry type=INJECT
kdrv_mc_test --soak 120
kdrv_mc_test --soak 600
```
