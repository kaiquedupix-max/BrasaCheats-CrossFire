// Kernel driver client (Kdrv4 IOCTL surface) for CrossFire.
// Game memory reads use the Kdrv IOCTL surface; no direct RPM path.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

// Existing driver surface - unchanged.
#define KDRV_OP_READ        0x222004u
#define KDRV_OP_GET_BASE    0x22200Cu
#define KDRV_OP_MODULES     0x222010u
#define KDRV_OP_REGISTER    0x222014u

#define KDRV_MAX_READ       0x0FC0u
#define KDRV_MAX_MODULES    53

#pragma pack(push, 1)
typedef struct {
    ULONG     op;
    ULONG     pid;
    ULONGLONG src;
    ULONGLONG dst;
    ULONGLONG size;
    LONG      status;
    ULONGLONG base;
    ULONGLONG image_size;
    ULONG     status2;
    UCHAR     reserved[4040];
} KDRV_CMD;

typedef struct {
    ULONGLONG base;
    ULONG     size;
    char      name[64];
} KDRV_MODULE;
#pragma pack(pop)

struct DrvCounters {
    ULONGLONG ioctl_calls;
    ULONGLONG read_ioctls;
    ULONGLONG read_bytes;
};

bool      drv_open();
void      drv_close();
bool      drv_is_open();
DWORD     drv_build_id();

bool      drv_register_pid(DWORD pid);
ULONGLONG drv_base(DWORD pid);
int       drv_modules(DWORD pid, KDRV_MODULE* out, int max);

bool      drv_read(DWORD pid, uint64_t addr, void* out, uint32_t size);
void      drv_counters_snapshot(DrvCounters* out);

// convenience readers
bool      drv_read_u64(DWORD pid, uint64_t addr, uint64_t* out);
bool      drv_read_f32(DWORD pid, uint64_t addr, float* out);

DWORD     drv_find_pid();
uint64_t  drv_module_base(DWORD pid, const char* name);
