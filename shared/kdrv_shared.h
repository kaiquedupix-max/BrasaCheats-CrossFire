#ifndef KDRV_SHARED_H
#define KDRV_SHARED_H

#define KDRV_CMD_MAX 4096

/* Bumped by tools/bump_kdrv_build_id.ps1 before every packaged build. */
#define KDRV_BUILD_ID 4079u

#define OP_PING      0
#define OP_READ      1
#define OP_GET_BASE  3
#define OP_MODULES   4

#pragma pack(push, 1)
typedef struct {
	ULONGLONG base;
	ULONG     size;
	CHAR      name[64];
} MOD_ENTRY;

typedef struct _KDRV_CMD {
	ULONG     op;
	ULONG     pid;
	ULONGLONG src;
	ULONGLONG dst;
	ULONGLONG size;
	LONG      status;
	ULONGLONG base;
	ULONGLONG image_size;
	ULONG     status2;
	UCHAR     reserved[KDRV_CMD_MAX - 56];
} KDRV_CMD;
#pragma pack(pop)

#ifndef FILE_DEVICE_UNKNOWN
#define FILE_DEVICE_UNKNOWN 0x22
#endif
#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0
#endif
#ifndef FILE_ANY_ACCESS
#define FILE_ANY_ACCESS 0
#endif
#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) ((DeviceType) << 16 | (Access) << 14 | (Function) << 2 | (Method))
#endif

#define KDRV_DEVICE_TYPE FILE_DEVICE_UNKNOWN
#define IOCTL_KDRV_PING     CTL_CODE(KDRV_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KDRV_READ     CTL_CODE(KDRV_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KDRV_BASE     CTL_CODE(KDRV_DEVICE_TYPE, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KDRV_MODULES       CTL_CODE(KDRV_DEVICE_TYPE, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KDRV_REGISTER_PID  CTL_CODE(KDRV_DEVICE_TYPE, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KDRV_GET_VERSION      CTL_CODE(KDRV_DEVICE_TYPE, 0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_KDRV_HASH_MODULE_TEXT CTL_CODE(KDRV_DEVICE_TYPE, 0x807, METHOD_BUFFERED, FILE_ANY_ACCESS)

#pragma pack(push, 1)
typedef struct _KDRV_VERSION_INFO {
	ULONG struct_size;
	ULONG build_id;
	CHAR  text_sha256[65];
} KDRV_VERSION_INFO;
#pragma pack(pop)

#ifdef _MSC_VER
static_assert(sizeof(KDRV_CMD) == KDRV_CMD_MAX, "cmd size mismatch");
static_assert(sizeof(KDRV_VERSION_INFO) == 73, "version info size mismatch");
static_assert(sizeof(MOD_ENTRY) * 24 <= sizeof(KDRV_CMD) - 56, "modules overflow check");
#endif

#endif
