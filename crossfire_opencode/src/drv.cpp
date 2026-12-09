#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include <ctype.h>
#include "drv.h"
#include "aim.h"

static_assert(sizeof(KDRV_CMD) == 4096, "KDRV_CMD must be 4096 bytes");
static_assert(offsetof(KDRV_CMD, status)   == 0x20, "status must be 0x20");
static_assert(offsetof(KDRV_CMD, base)     == 0x24, "base must be 0x24");
static_assert(offsetof(KDRV_CMD, status2)  == 0x34, "status2 must be 0x34");
static_assert(offsetof(KDRV_CMD, reserved) == 0x38, "reserved must be 0x38");
static_assert(sizeof(KDRV_MODULE) == 76, "KDRV_MODULE must be 76 bytes");

static HANDLE g_dev = INVALID_HANDLE_VALUE;
static SRWLOCK g_lock = SRWLOCK_INIT;
static DWORD g_driver_build_id = 0;
static volatile LONG64 g_ioctl_calls = 0;
static volatile LONG64 g_read_ioctls = 0;
static volatile LONG64 g_read_bytes = 0;

// Private minimal definitions for enumerating already-created device objects.
// This only opens an existing Kdrv4 instance; it never creates or loads a driver.
struct KDRV_UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};

struct KDRV_OBJECT_ATTRIBUTES {
    ULONG Length;
    HANDLE RootDirectory;
    KDRV_UNICODE_STRING* ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
};

struct KDRV_OBJECT_DIRECTORY_INFORMATION {
    KDRV_UNICODE_STRING Name;
    KDRV_UNICODE_STRING TypeName;
};

typedef LONG (NTAPI* NtOpenDirectoryObjectFn)(
    PHANDLE, ACCESS_MASK, KDRV_OBJECT_ATTRIBUTES*);
typedef LONG (NTAPI* NtQueryDirectoryObjectFn)(
    HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, PULONG, PULONG);
typedef LONG (NTAPI* NtCloseFn)(HANDLE);

#pragma pack(push, 1)
struct KDRV_VERSION_INFO_LOCAL {
    ULONG struct_size;
    ULONG build_id;
    CHAR text_hash[65];
};
#pragma pack(pop)

// Keep synchronized with KDRV_BUILD_ID in shared/kdrv_shared.h. This client
// must not attach to a pre-hardening driver build.
static constexpr DWORD KDRV_REQUIRED_BUILD_ID = 4080u;

static bool has_hex_hash(const char* hash)
{
    if (!hash) return false;
    for (int i = 0; i < 8; ++i)
        if (!isxdigit((unsigned char)hash[i])) return false;
    return true;
}

static bool verify_device(HANDLE device, DWORD* build_id)
{
    KDRV_VERSION_INFO_LOCAL version{};
    version.struct_size = sizeof(version);
    ULONG returned = 0;
    if (!DeviceIoControl(device, 0x222018, &version, sizeof(version),
                         &version, sizeof(version), &returned, nullptr) ||
        returned != sizeof(version) ||
        version.struct_size != sizeof(version) ||
        version.build_id != KDRV_REQUIRED_BUILD_ID ||
        !has_hex_hash(version.text_hash))
        return false;
    if (build_id) *build_id = version.build_id;
    return true;
}

static HANDLE open_path(const wchar_t* path, DWORD* build_id)
{
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return h;
    if (verify_device(h, build_id)) return h;
    CloseHandle(h);
    return INVALID_HANDLE_VALUE;
}

static HANDLE open_existing_kdrv(DWORD* build_id)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return INVALID_HANDLE_VALUE;
    auto open_directory = (NtOpenDirectoryObjectFn)GetProcAddress(
        ntdll, "NtOpenDirectoryObject");
    auto query_directory = (NtQueryDirectoryObjectFn)GetProcAddress(
        ntdll, "NtQueryDirectoryObject");
    auto nt_close = (NtCloseFn)GetProcAddress(ntdll, "NtClose");
    if (!open_directory || !query_directory || !nt_close)
        return INVALID_HANDLE_VALUE;

    KDRV_UNICODE_STRING directory_name{};
    directory_name.Length = (USHORT)(wcslen(L"\\Device") * sizeof(WCHAR));
    directory_name.MaximumLength = directory_name.Length;
    directory_name.Buffer = (PWSTR)L"\\Device";

    KDRV_OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    attributes.ObjectName = &directory_name;
    attributes.Attributes = 0x40; // OBJ_CASE_INSENSITIVE

    HANDLE directory = nullptr;
    if (open_directory(&directory, 0x0001, &attributes) < 0) // DIRECTORY_QUERY
        return INVALID_HANDLE_VALUE;

    HANDLE best = INVALID_HANDLE_VALUE;
    DWORD best_build = 0;
    ULONG context = 0;
    for (;;) {
        BYTE buffer[1024]{};
        ULONG returned = 0;
        const LONG status = query_directory(directory, buffer, sizeof(buffer),
                                             TRUE, FALSE, &context, &returned);
        if (status < 0) break;

        const auto* entry =
            (const KDRV_OBJECT_DIRECTORY_INFORMATION*)buffer;
        // prefix built at runtime: no "Kdrv4_" literal in .rdata
        const wchar_t pfx[7] = { L'K',L'd',L'r',L'v',L'4',L'_',0 };
        if (!entry->Name.Buffer || entry->Name.Length < 6 * sizeof(WCHAR) ||
            _wcsnicmp(entry->Name.Buffer, pfx, 6) != 0)
            continue;

        wchar_t path[256]{};
        const int chars = entry->Name.Length / sizeof(WCHAR);
        if (_snwprintf_s(path, sizeof(path) / sizeof(path[0]), _TRUNCATE,
                         L"\\\\?\\GLOBALROOT\\Device\\%.*ls",
                         chars, entry->Name.Buffer) < 0)
            continue;

        DWORD candidate_build = 0;
        HANDLE candidate = open_path(path, &candidate_build);
        if (candidate == INVALID_HANDLE_VALUE) continue;
        if (best == INVALID_HANDLE_VALUE || candidate_build > best_build) {
            if (best != INVALID_HANDLE_VALUE) CloseHandle(best);
            best = candidate;
            best_build = candidate_build;
        } else {
            CloseHandle(candidate);
        }
    }

    nt_close(directory);
    if (best != INVALID_HANDLE_VALUE && build_id) *build_id = best_build;
    return best;
}

static bool ioctl_once(DWORD code, KDRV_CMD* cmd)
{
    ULONG returned = 0;
    InterlockedIncrement64(&g_ioctl_calls);
    AcquireSRWLockExclusive(&g_lock);
    BOOL ok = DeviceIoControl(g_dev, code, cmd, sizeof(*cmd),
                              cmd, sizeof(*cmd), &returned, nullptr);
    ReleaseSRWLockExclusive(&g_lock);
    return ok && returned == sizeof(*cmd) && cmd->status == 0;
}

bool drv_open()
{
    if (g_dev != INVALID_HANDLE_VALUE) return true;
    // Prefer the bundled MouClass fork, then retain the legacy Kdrv4 aliases.
    wchar_t p0[12], p1[12], p2[12];
    p0[0]=L'\\'; p0[1]=L'\\'; p0[2]=L'.'; p0[3]=L'\\';
    p0[4]=L'K';  p0[5]=L'd';  p0[6]=L'r'; p0[7]=L'v';  p0[8]=L'4';
    p0[9]=L'M';  p0[10]=L'c'; p0[11]=0;
    p1[0]=L'\\'; p1[1]=L'\\'; p1[2]=L'.'; p1[3]=L'\\';
    p1[4]=L'N';  p1[5]=L't';  p1[6]=L'P'; p1[7]=L'o';  p1[8]=L'r';  p1[9]=L't'; p1[10]=0;
    p2[0]=L'\\'; p2[1]=L'\\'; p2[2]=L'.'; p2[3]=L'\\';
    p2[4]=L'K';  p2[5]=L'd';  p2[6]=L'r'; p2[7]=L'v';  p2[8]=L'4';  p2[9]=0;
    const wchar_t* aliases[] = { p0, p1, p2 };
    for (const wchar_t* path : aliases) {
        DWORD build_id = 0;
        HANDLE h = open_path(path, &build_id);
        if (h != INVALID_HANDLE_VALUE) {
            g_dev = h;
            g_driver_build_id = build_id;
            return true;
        }
    }
    g_dev = open_existing_kdrv(&g_driver_build_id);
    return g_dev != INVALID_HANDLE_VALUE;
}

void drv_close()
{
    aim_release();  // libera LMB antes de fechar o handle
    if (g_dev != INVALID_HANDLE_VALUE) {
        CloseHandle(g_dev);
        g_dev = INVALID_HANDLE_VALUE;
    }
    g_driver_build_id = 0;
}

bool drv_is_open() { return g_dev != INVALID_HANDLE_VALUE; }
DWORD drv_build_id() { return g_driver_build_id; }

bool drv_register_pid(DWORD pid)
{
    if (g_dev == INVALID_HANDLE_VALUE || !pid) return false;
    KDRV_CMD cmd{};
    cmd.op = 5;   // OP_REGISTER_PID
    cmd.pid = pid;
    if (!ioctl_once(KDRV_OP_REGISTER, &cmd)) return false;
    return true;
}

ULONGLONG drv_base(DWORD pid)
{
    if (g_dev == INVALID_HANDLE_VALUE || !pid) return 0;
    KDRV_CMD cmd{};
    cmd.op = 3;   // OP_GET_BASE
    cmd.pid = pid;
    if (!ioctl_once(KDRV_OP_GET_BASE, &cmd)) return 0;
    return cmd.base;
}

int drv_modules(DWORD pid, KDRV_MODULE* out, int max)
{
    if (g_dev == INVALID_HANDLE_VALUE || !pid || !out || max <= 0) return 0;
    KDRV_CMD cmd{};
    cmd.op = 4;   // OP_MODULES
    cmd.pid = pid;
    if (!ioctl_once(KDRV_OP_MODULES, &cmd)) return 0;
    int n = (int)cmd.status2;
    if (n > KDRV_MAX_MODULES) n = KDRV_MAX_MODULES;
    if (n > max) n = max;
    memcpy(out, cmd.reserved, (size_t)n * sizeof(KDRV_MODULE));
    return n;
}

bool drv_read(DWORD pid, uint64_t addr, void* out, uint32_t size)
{
    if (g_dev == INVALID_HANDLE_VALUE || !pid || !out || !size) return false;
    if (addr < 0x10000) return false;

    uint8_t* dst = (uint8_t*)out;
    uint64_t cur = addr;
    uint32_t left = size;
    while (left) {
        uint32_t chunk = left < KDRV_MAX_READ ? left : KDRV_MAX_READ;
        KDRV_CMD cmd{};
        cmd.op = 1;  // OP_READ
        cmd.pid = pid;
        cmd.src = cur;
        cmd.size = chunk;
        InterlockedIncrement64(&g_read_ioctls);
        if (!ioctl_once(KDRV_OP_READ, &cmd)) return false;
        InterlockedExchangeAdd64(&g_read_bytes, chunk);
        memcpy(dst, cmd.reserved, chunk);
        dst += chunk;
        cur += chunk;
        left -= chunk;
    }
    return true;
}

void drv_counters_snapshot(DrvCounters* out)
{
    if (!out) return;
    out->ioctl_calls = (ULONGLONG)InterlockedCompareExchange64(&g_ioctl_calls, 0, 0);
    out->read_ioctls = (ULONGLONG)InterlockedCompareExchange64(&g_read_ioctls, 0, 0);
    out->read_bytes = (ULONGLONG)InterlockedCompareExchange64(&g_read_bytes, 0, 0);
}

bool drv_read_u64(DWORD pid, uint64_t addr, uint64_t* out)
{
    return out && drv_read(pid, addr, out, sizeof(*out));
}

bool drv_read_f32(DWORD pid, uint64_t addr, float* out)
{
    return out && drv_read(pid, addr, out, sizeof(*out));
}

DWORD drv_find_pid()
{
    static const wchar_t* titles[] = {
        L"CrossFire", L"CrossFireW", L"CrossFireNA", L"CrossFireEU",
        L"CrossFire BR", nullptr
    };
    for (int i = 0; titles[i]; ++i) {
        HWND hw = FindWindowW(nullptr, titles[i]);
        if (!hw) hw = FindWindowW(titles[i], nullptr);
        if (hw) {
            DWORD pid = 0;
            GetWindowThreadProcessId(hw, &pid);
            if (pid) return pid;
        }
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"crossfire.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"cf.exe") == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

uint64_t drv_module_base(DWORD pid, const char* name)
{
    KDRV_MODULE mods[KDRV_MAX_MODULES]{};
    int n = drv_modules(pid, mods, KDRV_MAX_MODULES);
    for (int i = 0; i < n; ++i)
        if (_stricmp(mods[i].name, name) == 0) return mods[i].base;
    return 0;
}

bool drv_read_batch(KdrvBatchCmd* bc)
{
    // drv_read ainda usa IOCTL_KDRV_READ direto — batch é o caminho preferencial
    if (g_dev == INVALID_HANDLE_VALUE || !bc) return false;
    ULONG returned = 0;
    InterlockedIncrement64(&g_ioctl_calls);
    AcquireSRWLockExclusive(&g_lock);
    BOOL ok = DeviceIoControl(g_dev, IOCTL_KDRV_BATCH_READ_VAL,
                              bc, sizeof(*bc), bc, sizeof(*bc),
                              &returned, nullptr);
    ReleaseSRWLockExclusive(&g_lock);
    if (!ok || returned != sizeof(*bc)) return false;
    // acumula contadores para os descs bem-sucedidos
    for (ULONG i = 0; i < bc->count && i < 64; i++) {
        if (bc->fail_mask & (1ULL << i)) continue;
        InterlockedIncrement64(&g_read_ioctls);
        InterlockedExchangeAdd64(&g_read_bytes, bc->desc[i].size);
    }
    return true;
}
