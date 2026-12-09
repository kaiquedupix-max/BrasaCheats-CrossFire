#ifndef KDRV4MC_SHARED_H
#define KDRV4MC_SHARED_H

/*
 * kdrv4mc_shared.h — MouClass fork extensions.
 * Include after windows.h (user mode) or after wdm/ntifs (kernel mode).
 * kdrv_shared.h is pulled in here; its CTL_CODE guards work in both modes.
 */

#ifndef _KERNEL_MODE
#  include <windows.h>
#  ifndef NTSTATUS
     typedef LONG NTSTATUS;
#  endif
#endif

#include "kdrv_shared.h"

/* New IOCTL codes — appended after 0x807, never renumbered. */
#define IOCTL_KDRV4MC_INJECT     CTL_CODE(KDRV_DEVICE_TYPE, 0x808, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KDRV4MC_RING_DUMP  CTL_CODE(KDRV_DEVICE_TYPE, 0x809, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KDRV4MC_TRACE      CTL_CODE(KDRV_DEVICE_TYPE, 0x80A, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define KDRV4MC_MAX_MOVES 64

#pragma pack(push, 1)
typedef struct {
    INT32  dx;
    INT32  dy;
    USHORT buttons;   /* MOUSE_LEFT_BUTTON_DOWN/UP etc. from ntddmou.h */
    USHORT _pad;
} KDRV4MC_MOVE;

typedef struct {
    ULONG       count;
    LONG        status;
    ULONG       _pad;
    KDRV4MC_MOVE moves[KDRV4MC_MAX_MOVES];
} KDRV4MC_INJECT;
#pragma pack(pop)

/*
 * IOCTL_KDRV4MC_RING_DUMP
 * Input:  nothing (inputSize may be 0)
 * Output: KDRV4MC_RING_DUMP, variable-length; allocate sizeof header + KDRV4MC_RING_SIZE
 */
#define KDRV4MC_RING_SIZE 65536

#pragma pack(push, 1)
typedef struct {
    ULONG  valid_bytes;  /* bytes written into data[] */
    ULONG  _pad;
    UCHAR  data[1];      /* actual ring bytes follow */
} KDRV4MC_RING_DUMP;
#pragma pack(pop)

/*
 * IOCTL_KDRV4MC_TRACE — in-process IntersectSegment via kernel APC.
 * Input+Output: KDRV4MC_TRACE_PKT (56 bytes, same buffer for both).
 *
 * APC page layout (PAGE_READWRITE alloc → MDL write → ZwProtect(PAGE_EXECUTE_READ)):
 *   +0x000  TraceArg struct (40 bytes)
 *           +0x00  fn_ptr   uint64  IntersectSegment VA
 *           +0x08  iface_va uint64  ILTPhysics* VA
 *           +0x10  query_va uint64  &IntersectQuery (= page+0x040)
 *           +0x18  result_va uint64 &IntersectInfo  (= page+0x080)
 *           +0x20  done     uint8   set to 1 by stub after call
 *           +0x21  vis      uint8   IntersectSegment return value
 *   +0x040  IntersectQuery  (0x40 bytes, zeroed + filled per call)
 *   +0x080  IntersectInfo   (0x2C bytes, zeroed per call)
 *   +0x100  Shellcode stub  (~49 bytes, written once at page alloc)
 */
#pragma pack(push, 1)
typedef struct {
    ULONG     pid;         /* 0x00: game process PID                        */
    float     from[3];     /* 0x04: camera position (world space)           */
    float     to[3];       /* 0x10: target head position (world space)      */
    ULONG     _pad0;       /* 0x1C: align fn_va to 8                        */
    ULONGLONG fn_va;       /* 0x20: IntersectSegment absolute VA (0=skip)   */
    ULONGLONG iface_va;    /* 0x28: ILTPhysics* absolute VA                 */
    UCHAR     visible;     /* 0x30: output: 1=clear, 0=occluded             */
    UCHAR     err;         /* 0x31: 0=ok, 1=timeout, 2=no_fn, 3=fail       */
    USHORT    _pad1;       /* 0x32                                          */
    ULONG     latency_us;  /* 0x34: round-trip time                         */
} KDRV4MC_TRACE_PKT;      /* 0x38 = 56 bytes                               */
#pragma pack(pop)

#ifdef _MSC_VER
static_assert(IOCTL_KDRV4MC_INJECT    == 0x222020, "inject ioctl mismatch");
static_assert(IOCTL_KDRV4MC_RING_DUMP == 0x222024, "ring_dump ioctl mismatch");
static_assert(IOCTL_KDRV4MC_TRACE     == 0x222028, "trace ioctl mismatch");
#endif

#endif /* KDRV4MC_SHARED_H */
