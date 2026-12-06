// Enumerate existing Kdrv4 device objects and test READ on each.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { USHORT Length; USHORT MaximumLength; PWSTR Buffer; } US;
typedef struct { ULONG Length; HANDLE RootDirectory; US* ObjectName; ULONG Attributes;
                 PVOID SecurityDescriptor; PVOID SecurityQualityOfService; } OA;
typedef struct { US Name; US TypeName; } ODI;
typedef LONG (NTAPI* FnOpen)(PHANDLE, ACCESS_MASK, OA*);
typedef LONG (NTAPI* FnQuery)(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, PULONG, PULONG);
typedef LONG (NTAPI* FnClose)(HANDLE);

#pragma pack(push,1)
typedef struct { ULONG op,pid; ULONGLONG src,dst,size; LONG status; ULONGLONG base,image_size; ULONG status2; UCHAR reserved[4040]; } CMD;
#pragma pack(pop)

int main(int argc, char** argv)
{
    (void)freopen("C:\\Users\\maciotahook\\Desktop\\kdrv\\crossfire_opencode\\build\\dev_out.txt", "w", stdout);
    setvbuf(stdout, nullptr, _IONBF, 0);
    DWORD pid = (argc > 1) ? (DWORD)strtoul(argv[1], nullptr, 0) : 0;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    auto op = (FnOpen)GetProcAddress(nt, "NtOpenDirectoryObject");
    auto qr = (FnQuery)GetProcAddress(nt, "NtQueryDirectoryObject");
    auto cl = (FnClose)GetProcAddress(nt, "NtClose");
    US dn{}; dn.Length = (USHORT)(wcslen(L"\\Device")*2); dn.MaximumLength = dn.Length; dn.Buffer = (PWSTR)L"\\Device";
    OA oa{}; oa.Length = sizeof(oa); oa.ObjectName = &dn; oa.Attributes = 0x40;
    HANDLE dir = nullptr;
    if (op(&dir, 0x0001, &oa) < 0) { printf("open dir failed\n"); return 1; }
    ULONG ctx = 0;
    for (;;) {
        BYTE buf[1024]{}; ULONG ret = 0;
        if (qr(dir, buf, sizeof(buf), TRUE, FALSE, &ctx, &ret) < 0) break;
        auto* e = (ODI*)buf;
        if (!e->Name.Buffer || e->Name.Length < 6*2) continue;
        if (_wcsnicmp(e->Name.Buffer, L"Kdrv4_", 6) != 0) continue;
        wchar_t name[128]{}; int n = e->Name.Length/2;
        wcsncpy(name, e->Name.Buffer, n);
        wchar_t path[256]{};
        _snwprintf_s(path, 256, _TRUNCATE, L"\\\\?\\GLOBALROOT\\Device\\%ls", name);
        HANDLE h = CreateFileW(path, GENERIC_READ|GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        printf("device '%ls' open=%d err=%lu\n", name, h != INVALID_HANDLE_VALUE, GetLastError());
        if (h == INVALID_HANDLE_VALUE) continue;
        // version
        struct { ULONG size, build; CHAR sha[65]; } ver{}; ver.size = sizeof(ver);
        ULONG rr = 0;
        BOOL vok = DeviceIoControl(h, 0x222018, &ver, sizeof(ver), &ver, sizeof(ver), &rr, nullptr);
        printf("  version ok=%d build=%lu sha65=%d\n", vok, ver.build, (int)strlen(ver.sha));
        if (pid) {
            CMD cmd{}; cmd.op = 5; cmd.pid = pid;
            BOOL rok = DeviceIoControl(h, 0x222014, &cmd, sizeof(cmd), &cmd, sizeof(cmd), &rr, nullptr);
            printf("  register ok=%d status=0x%X\n", rok, cmd.status);
            CMD rd{}; rd.op = 1; rd.pid = pid; rd.src = 0x140000000ULL; rd.size = 2;
            BOOL dok = DeviceIoControl(h, 0x222004, &rd, sizeof(rd), &rd, sizeof(rd), &rr, nullptr);
            printf("  read ok=%d err=%lu ret=%lu status=0x%X bytes=%02X %02X\n",
                   dok, GetLastError(), rr, rd.status, rd.reserved[0], rd.reserved[1]);
            const ULONGLONG probes[] = { 0x140001000ULL, 0x1405F8B50ULL, 0x140000000ULL,
                                         0x7FFB6C47EF20ULL };
            for (int i = 0; i < 4; ++i) {
                CMD q{}; q.op = 1; q.pid = pid; q.src = probes[i]; q.size = 8;
                BOOL qok = DeviceIoControl(h, 0x222004, &q, sizeof(q), &q, sizeof(q), &rr, nullptr);
                printf("  probe 0x%llX ok=%d err=%lu status=0x%X first=%02X %02X %02X %02X\n",
                       (unsigned long long)probes[i], qok, GetLastError(), q.status,
                       q.reserved[0], q.reserved[1], q.reserved[2], q.reserved[3]);
            }
            // Read the overlay process if it is running, for comparison.
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            DWORD ovpid = 0;
            if (snap != INVALID_HANDLE_VALUE) {
                PROCESSENTRY32W pe{}; pe.dwSize = sizeof(pe);
                if (Process32FirstW(snap, &pe)) do {
                    if (_wcsicmp(pe.szExeFile, L"audiodg2.exe") == 0) { ovpid = pe.th32ProcessID; break; }
                } while (Process32NextW(snap, &pe));
                CloseHandle(snap);
            }
            if (ovpid) {
                CMD rg2{}; rg2.op = 5; rg2.pid = ovpid;
                DeviceIoControl(h, 0x222014, &rg2, sizeof(rg2), &rg2, sizeof(rg2), &rr, nullptr);
                CMD rs2{}; rs2.op = 1; rs2.pid = ovpid; rs2.src = 0x140000000ULL; rs2.size = 2;
                BOOL sok2 = DeviceIoControl(h, 0x222004, &rs2, sizeof(rs2), &rs2, sizeof(rs2), &rr, nullptr);
                printf("  overlay pid=%lu read ok=%d err=%lu status=0x%X bytes=%02X %02X\n",
                       ovpid, sok2, GetLastError(), rs2.status, rs2.reserved[0], rs2.reserved[1]);
            }
            DWORD self = GetCurrentProcessId();
            CMD rg{}; rg.op = 5; rg.pid = self;
            DeviceIoControl(h, 0x222014, &rg, sizeof(rg), &rg, sizeof(rg), &rr, nullptr);
            CMD rs{}; rs.op = 1; rs.pid = self; rs.src = (ULONGLONG)(ULONG_PTR)&rg; rs.size = 4;
            BOOL sok = DeviceIoControl(h, 0x222004, &rs, sizeof(rs), &rs, sizeof(rs), &rr, nullptr);
            printf("  self read ok=%d err=%lu ret=%lu status=0x%X bytes=%02X %02X %02X %02X\n",
                   sok, GetLastError(), rr, rs.status, rs.reserved[0], rs.reserved[1],
                   rs.reserved[2], rs.reserved[3]);
        }
        CloseHandle(h);
    }
    cl(dir);
    return 0;
}
