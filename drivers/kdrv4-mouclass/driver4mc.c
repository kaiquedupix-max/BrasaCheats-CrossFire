/*
 * driver4mc.c — Kdrv4 fork with MouClass kernel mouse injection.
 * Device : \Device\Kdrv4Mc
 * Symlink: \DosDevices\Kdrv4Mc
 *
 * All existing IOCTL codes are identical to the base driver.
 * New codes: IOCTL_KDRV4MC_INJECT (0x222020), IOCTL_KDRV4MC_RING_DUMP (0x222024).
 *
 * Rule: the original driver/ folder is read-only. This file contains no
 * shared edits with it; both trees can coexist in the same kdmapper session
 * provided they use different device names (they do).
 */

#include <ntdef.h>
#include <ntifs.h>
#include <ntddkbd.h>
#include <ntddmou.h>
#include <ntimage.h>
#include <bcrypt.h>
#include <stddef.h>
#include "../../shared/kdrv4mc_shared.h"

/*
 * The public Windows Kit headers do not declare these internal APC helpers.
 * Keep the x64 ABI declarations local so this driver can be rebuilt with the
 * current WDK instead of relying on an older prebuilt binary.
 */
typedef VOID (NTAPI *PKNORMAL_ROUTINE)(
    PVOID NormalContext, PVOID SystemArgument1, PVOID SystemArgument2);
typedef enum _KAPC_ENVIRONMENT {
    OriginalApcEnvironment,
    AttachedApcEnvironment,
    CurrentApcEnvironment,
    InsertApcEnvironment
} KAPC_ENVIRONMENT;
typedef VOID (NTAPI *PKKERNEL_ROUTINE)(
    PKAPC Apc, PKNORMAL_ROUTINE *NormalRoutine, PVOID *NormalContext,
    PVOID *SystemArgument1, PVOID *SystemArgument2);
typedef VOID (NTAPI *PKRUNDOWN_ROUTINE)(PKAPC Apc);

NTKERNELAPI VOID NTAPI KeInitializeApc(
    PKAPC Apc, PKTHREAD Thread, KAPC_ENVIRONMENT Environment,
    PKKERNEL_ROUTINE KernelRoutine, PKRUNDOWN_ROUTINE RundownRoutine,
    PKNORMAL_ROUTINE NormalRoutine, KPROCESSOR_MODE ProcessorMode,
    PVOID NormalContext);
NTKERNELAPI BOOLEAN NTAPI KeInsertQueueApc(
    PKAPC Apc, PVOID SystemArgument1, PVOID SystemArgument2,
    KPRIORITY Increment);

typedef PETHREAD (NTAPI *PFN_PS_GET_NEXT_PROCESS_THREAD)(
    PEPROCESS Process, PETHREAD Thread);

/* Kernel-mode builds do not link the user-mode floating-point runtime. */
int _fltused = 0;

static_assert(IOCTL_KDRV_PING             == 0x222000, "ping ioctl mismatch");
static_assert(IOCTL_KDRV_MODULES          == 0x222010, "modules ioctl mismatch");
static_assert(IOCTL_KDRV_GET_VERSION      == 0x222018, "version ioctl mismatch");
static_assert(IOCTL_KDRV_HASH_MODULE_TEXT == 0x22201C, "hash_module_text ioctl mismatch");
static_assert(IOCTL_KDRV4MC_INJECT        == 0x222020, "inject ioctl mismatch");
static_assert(IOCTL_KDRV4MC_RING_DUMP     == 0x222024, "ring_dump ioctl mismatch");
static_assert(IOCTL_KDRV4MC_TRACE         == 0x222028, "trace ioctl mismatch");

PVOID PsGetProcessSectionBaseAddress(_In_ PEPROCESS Process);
PVOID PsGetProcessPeb(_In_ PEPROCESS Process);

extern POBJECT_TYPE *IoDriverObjectType;

NTSYSAPI NTSTATUS NTAPI ObReferenceObjectByName(
    _In_     PUNICODE_STRING ObjectName,
    _In_     ULONG           Attributes,
    _In_opt_ PACCESS_STATE   AccessState,
    _In_opt_ ACCESS_MASK     DesiredAccess,
    _In_opt_ POBJECT_TYPE    ObjectType,
    _In_     KPROCESSOR_MODE AccessMode,
    _In_opt_ PVOID           ParseContext,
    _Out_    PVOID           *Object
);

typedef struct {
    unsigned char Reserved1[2];
    unsigned char BeingDebugged;
    unsigned char Reserved2[1];
    PVOID Reserved3[2];
    PVOID Ldr;
    PVOID ProcessParameters;
} K_PEB;

typedef struct {
    ULONG Length;
    BOOLEAN Initialized;
    PVOID SsHandle;
    LIST_ENTRY InLoadOrderModuleList;
    LIST_ENTRY InMemoryOrderModuleList;
    LIST_ENTRY InInitOrderModuleList;
} K_PEB_LDR_DATA;

typedef struct {
    LIST_ENTRY InLoadOrderLinks;
    LIST_ENTRY InMemoryOrderLinks;
    LIST_ENTRY InInitOrderLinks;
    PVOID DllBase;
    PVOID EntryPoint;
    ULONG SizeOfImage;
    UNICODE_STRING FullDllName;
    UNICODE_STRING BaseDllName;
} K_LDR_DATA_TABLE_ENTRY;

/* -------------------------------------------------------------------------
 * Globals shared with the base driver pattern (identical roles)
 * ---------------------------------------------------------------------- */
PDRIVER_OBJECT g_DriverObject = NULL;
PVOID g_DriverBase = NULL;
SIZE_T g_DriverSize = 0;
static PDEVICE_OBJECT g_KdrvDeviceObject = NULL;
static ULONG g_DriverTextFnv = 0;
static PVOID g_MappedBase = NULL;
static ULONG g_MappedSize = 0;
static volatile LONG g_pool_live_allocations;
static volatile LONG64 g_pool_last_log_ms;

/* -------------------------------------------------------------------------
 * Pool helpers (identical to base)
 * ---------------------------------------------------------------------- */
static PVOID KdrvAllocatePool(SIZE_T size, ULONG tag)
{
    PVOID p = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, tag);
    if (p) InterlockedIncrement(&g_pool_live_allocations);
    return p;
}

static VOID KdrvFreePool(PVOID p, ULONG tag)
{
    if (!p) return;
    ExFreePoolWithTag(p, tag);
    InterlockedDecrement(&g_pool_live_allocations);
}

static VOID KdrvLogPoolCount(VOID)
{
    ULONGLONG qpc = 0;
    const LONG64 now_ms = (LONG64)(KeQueryInterruptTimePrecise(&qpc) / 10000ULL);
    LONG64 last = InterlockedCompareExchange64(&g_pool_last_log_ms, 0, 0);
    if (!last) { InterlockedCompareExchange64(&g_pool_last_log_ms, now_ms, 0); return; }
    if (now_ms - last >= 30000 &&
        InterlockedCompareExchange64(&g_pool_last_log_ms, now_ms, last) == last)
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
            "[KDRV4MC:POOL] allocations=%ld\n",
            InterlockedCompareExchange(&g_pool_live_allocations, 0, 0));
}

/* -------------------------------------------------------------------------
 * Image helpers (identical to base)
 * ---------------------------------------------------------------------- */
static NTSTATUS KdrvGetImageSize(PVOID imageBase, PULONG imageSize)
{
    if (!imageBase || !imageSize) return STATUS_INVALID_PARAMETER;
    __try {
        PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)imageBase;
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < sizeof(*dos) ||
            dos->e_lfanew > 0x100000) return STATUS_INVALID_IMAGE_FORMAT;
        PIMAGE_NT_HEADERS64 nt = (PIMAGE_NT_HEADERS64)((PUCHAR)imageBase + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE ||
            nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
            nt->OptionalHeader.SizeOfImage < 0x1000 ||
            nt->OptionalHeader.SizeOfImage > 0x40000000)
            return STATUS_INVALID_IMAGE_FORMAT;
        *imageSize = nt->OptionalHeader.SizeOfImage;
        return STATUS_SUCCESS;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}

/* FNV-1a 32-bit sobre a secção .text do driver — substitui SHA-256 no GET_VERSION */
static ULONG KdrvFnv1a(const UCHAR *data, ULONG size)
{
    ULONG h = 0x811c9dc5UL;
    for (ULONG i = 0; i < size; i++) { h ^= data[i]; h *= 0x01000193UL; }
    return h;
}

static ULONG KdrvFnv1aTextSection(PVOID imageBase, ULONG imageSize)
{
    ULONG textRva = 0, textSize = 0;
    __try {
        PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)imageBase;
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < sizeof(*dos) ||
            (ULONG)dos->e_lfanew > imageSize - sizeof(IMAGE_NT_HEADERS64)) return 0;
        PIMAGE_NT_HEADERS64 nt = (PIMAGE_NT_HEADERS64)((PUCHAR)imageBase + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        PIMAGE_SECTION_HEADER sec = IMAGE_FIRST_SECTION(nt);
        for (USHORT i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            if (RtlCompareMemory(sec[i].Name, ".text", 5) == 5) {
                textRva  = sec[i].VirtualAddress;
                textSize = sec[i].Misc.VirtualSize;
                break;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (!textSize || textRva > imageSize || textSize > imageSize - textRva) return 0;
    return KdrvFnv1a((PUCHAR)imageBase + textRva, textSize);
}

static NTSTATUS KdrvHashImageText(PVOID imageBase, ULONG imageSize, PCHAR hashOut)
{
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    PUCHAR hashObject = NULL;
    NTSTATUS status = STATUS_INVALID_IMAGE_FORMAT;
    ULONG objectLength = 0, propertyLength = 0;
    UCHAR digest[32] = {};
    PIMAGE_DOS_HEADER dos;
    PIMAGE_NT_HEADERS64 nt;
    PIMAGE_SECTION_HEADER section;
    ULONG textRva = 0, textSize = 0;
    static const CHAR hex[] = "0123456789abcdef";

    if (!imageBase || !imageSize || !hashOut) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(hashOut, 65);
    __try {
        dos = (PIMAGE_DOS_HEADER)imageBase;
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < sizeof(*dos) ||
            dos->e_lfanew > imageSize - sizeof(IMAGE_NT_HEADERS64)) goto Exit;
        nt = (PIMAGE_NT_HEADERS64)((PUCHAR)imageBase + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE ||
            nt->OptionalHeader.SizeOfImage != imageSize ||
            nt->FileHeader.NumberOfSections == 0 ||
            nt->FileHeader.NumberOfSections > 96) goto Exit;
        section = IMAGE_FIRST_SECTION(nt);
        for (USHORT i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            if (RtlCompareMemory(section[i].Name, ".text", 5) != 5) continue;
            textRva = section[i].VirtualAddress;
            textSize = section[i].Misc.VirtualSize;
            if (!textSize || textRva > imageSize || textSize > imageSize - textRva) goto Exit;
            break;
        }
        if (!textSize) goto Exit;
        status = STATUS_SUCCESS;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { status = GetExceptionCode(); goto Exit; }

    status = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    if (!NT_SUCCESS(status)) goto Exit;
    status = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
        (PUCHAR)&objectLength, sizeof(objectLength), &propertyLength, 0);
    if (!NT_SUCCESS(status) || !objectLength) goto Exit;
    hashObject = (PUCHAR)KdrvAllocatePool(objectLength, 'hDKK');
    if (!hashObject) { status = STATUS_INSUFFICIENT_RESOURCES; goto Exit; }
    status = BCryptCreateHash(algorithm, &hash, hashObject, objectLength, NULL, 0, 0);
    if (!NT_SUCCESS(status)) goto Exit;
    status = BCryptHashData(hash, (PUCHAR)imageBase + textRva, textSize, 0);
    if (!NT_SUCCESS(status)) goto Exit;
    status = BCryptFinishHash(hash, digest, sizeof(digest), 0);
    if (!NT_SUCCESS(status)) goto Exit;
    for (ULONG i = 0; i < sizeof(digest); ++i) {
        hashOut[i * 2]     = hex[digest[i] >> 4];
        hashOut[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    hashOut[64] = '\0';

Exit:
    if (hash)       BCryptDestroyHash(hash);
    if (hashObject) KdrvFreePool(hashObject, 'hDKK');
    if (algorithm)  BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!NT_SUCCESS(status)) RtlZeroMemory(hashOut, 65);
    return status;
}

/* -------------------------------------------------------------------------
 * PID allowlist (identical to base)
 * ---------------------------------------------------------------------- */
#define KDRV_PID_ALLOWLIST_CAP 16
static KSPIN_LOCK g_pid_lock;
static ULONG g_pid_allowlist[KDRV_PID_ALLOWLIST_CAP];
static ULONG g_pid_count = 0;

static BOOLEAN IsPidAllowed(ULONG pid)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_pid_lock, &irql);
    BOOLEAN found = FALSE;
    for (ULONG i = 0; i < g_pid_count; i++)
        if (g_pid_allowlist[i] == pid) { found = TRUE; break; }
    KeReleaseSpinLock(&g_pid_lock, irql);
    return found;
}

static NTSTATUS RegisterPid(ULONG pid)
{
    KIRQL irql;
    BOOLEAN duplicate = FALSE;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG count;
    KeAcquireSpinLock(&g_pid_lock, &irql);
    for (ULONG i = 0; i < g_pid_count; i++)
        if (g_pid_allowlist[i] == pid) { duplicate = TRUE; break; }
    if (!duplicate) {
        if (g_pid_count < KDRV_PID_ALLOWLIST_CAP)
            g_pid_allowlist[g_pid_count++] = pid;
        else
            status = STATUS_INSUFFICIENT_RESOURCES;
    }
    count = g_pid_count;
    KeReleaseSpinLock(&g_pid_lock, irql);
    if (NT_SUCCESS(status))
        DbgPrint("[KDRV4MC] REGISTER_PID pid=%lu result=%s count=%lu\n",
            pid, duplicate ? "duplicate-idempotent" : "registered", count);
    else
        DbgPrint("[KDRV4MC] REGISTER_PID rejected pid=%lu status=0x%08X\n", pid, (ULONG)status);
    return status;
}

/* =========================================================================
 * MouClass injection subsystem
 * ======================================================================= */

typedef VOID (NTAPI *PSERVICE_CALLBACK_ROUTINE)(
    PDEVICE_OBJECT DeviceObject,
    PMOUSE_INPUT_DATA InputDataStart,
    PMOUSE_INPUT_DATA InputDataEnd,
    PULONG InputDataConsumed
);

static PDEVICE_OBJECT             g_mc_device   = NULL; /* ClassDeviceObject — referenced */
static PDEVICE_OBJECT             g_mc_port_dev = NULL; /* port device (holds CONNECT_DATA) — referenced */
static PSERVICE_CALLBACK_ROUTINE  g_mc_service  = NULL; /* MouseClassServiceCallback */
static USHORT                     g_mc_unit_id  = 0;    /* UnitId from CONNECT_DATA extended layout */
static FAST_MUTEX                 g_mc_init_mtx;
static volatile LONG              g_mc_init_done = 0;

/* =========================================================================
 * Trace (IntersectSegment APC) subsystem
 * ======================================================================= */
static FAST_MUTEX g_trace_mutex;      /* serialises entire trace operation  */
static ULONG      g_trace_pid  = 0;   /* PID whose APC page we hold         */
static PVOID      g_trace_page = NULL; /* PAGE_EXECUTE_READWRITE in game VA  */
static ULONG      g_trace_first_results = 0;

/* KernelRoutine: frees the KAPC allocation; runs at APC_LEVEL (kernel). */
static VOID NTAPI TraceApcKernelRoutine(
    PKAPC                Apc,
    PKNORMAL_ROUTINE    *NormalRoutine,
    PVOID               *NormalContext,
    PVOID               *SystemArg1,
    PVOID               *SystemArg2)
{
    UNREFERENCED_PARAMETER(NormalRoutine);
    UNREFERENCED_PARAMETER(NormalContext);
    UNREFERENCED_PARAMETER(SystemArg1);
    UNREFERENCED_PARAMETER(SystemArg2);
    KdrvFreePool(Apc, 'kpAK');
}

/* x64 PIC stub (~49 bytes):
 *   void NormalRoutine(TraceArg* arg, PVOID, PVOID)   [rcx = arg]
 * Calls arg->fn_ptr(arg->iface_va, arg->query_va, arg->result_va),
 * writes the boolean return to arg->vis, then sets arg->done = 1.
 */
static const UCHAR g_trace_stub[] = {
    0x55,                         /* push rbp              */
    0x48, 0x89, 0xE5,             /* mov  rbp, rsp         */
    0x48, 0x83, 0xE4, 0xF0,       /* and  rsp, -16         */
    0x48, 0x83, 0xEC, 0x20,       /* sub  rsp, 20h         */
    0x49, 0x89, 0xCA,             /* mov  r10, rcx  (arg)  */
    0x49, 0x8B, 0x02,             /* mov  rax, [r10]       fn_ptr   */
    0x49, 0x8B, 0x4A, 0x08,       /* mov  rcx, [r10+08h]   iface_va */
    0x49, 0x8B, 0x52, 0x10,       /* mov  rdx, [r10+10h]   query_va */
    0x4D, 0x8B, 0x42, 0x18,       /* mov  r8,  [r10+18h]   result_va*/
    0xFF, 0xD0,                   /* call rax              */
    0x0F, 0xB6, 0xC0,             /* movzx eax, al         */
    0x41, 0x88, 0x42, 0x21,       /* mov  [r10+21h], al    vis      */
    0x41, 0xC6, 0x42, 0x20, 0x01, /* mov  byte [r10+20h],1 done     */
    0x48, 0x8B, 0xE5,             /* mov  rsp, rbp         */
    0x5D,                         /* pop  rbp              */
    0xC3                          /* ret                   */
};

/* Allocate or reuse the APC page in the game process.
 * Called with g_trace_mutex held.  Leaves g_trace_page valid on success. */
static NTSTATUS KdrvTraceEnsurePage(PEPROCESS proc, ULONG pid)
{
    if (g_trace_page && g_trace_pid == pid) return STATUS_SUCCESS;

    /* PID changed — abandon old page (leak in dead process VA, harmless). */
    g_trace_page = NULL;
    g_trace_pid  = 0;

    PVOID  page = NULL;
    SIZE_T sz   = 0x1000;
    KAPC_STATE apc;
    KeStackAttachProcess(proc, &apc);

    /* Aloca RW (sem execute) — evita página RWX observável */
    NTSTATUS st = ZwAllocateVirtualMemory(NtCurrentProcess(), &page, 0, &sz,
                                          MEM_COMMIT | MEM_RESERVE,
                                          PAGE_READWRITE);
    if (!NT_SUCCESS(st)) {
        KeUnstackDetachProcess(&apc);
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
            "[KDRV4MC:TRACE] page alloc pid=%lu st=0x%08X\n", pid, (ULONG)st);
        return st;
    }

    /* MDL: mapeia VA do processo em kernel-RW, escreve stub, libera mapeamento */
    PMDL mdl = IoAllocateMdl(page, (ULONG)sz, FALSE, FALSE, NULL);
    if (!mdl) {
        SIZE_T fsz = 0;
        ZwFreeVirtualMemory(NtCurrentProcess(), &page, &fsz, MEM_RELEASE);
        KeUnstackDetachProcess(&apc);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    __try { MmProbeAndLockPages(mdl, UserMode, IoWriteAccess); }
    __except(EXCEPTION_EXECUTE_HANDLER) {
        st = GetExceptionCode();
        IoFreeMdl(mdl);
        SIZE_T fsz = 0;
        ZwFreeVirtualMemory(NtCurrentProcess(), &page, &fsz, MEM_RELEASE);
        KeUnstackDetachProcess(&apc);
        return st;
    }
    PVOID kva = MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmNonCached,
                                              NULL, FALSE, NormalPagePriority);
    if (kva) {
        __try {
            RtlZeroMemory(kva, 0x1000);
            RtlCopyMemory((PUCHAR)kva + 0x100, g_trace_stub, sizeof(g_trace_stub));
        } __except(EXCEPTION_EXECUTE_HANDLER) { st = GetExceptionCode(); }
        MmUnmapLockedPages(kva, mdl);
    } else { st = STATUS_INSUFFICIENT_RESOURCES; }
    MmUnlockPages(mdl);
    IoFreeMdl(mdl);

    if (NT_SUCCESS(st)) {
        /* Troca proteção para PAGE_EXECUTE_READ — sem RWX em nenhum momento */
        PVOID  pb  = page;
        SIZE_T psz = 0x1000;
        ULONG  old = 0;
        st = ZwProtectVirtualMemory(NtCurrentProcess(), &pb, &psz,
                                     PAGE_EXECUTE_READ, &old);
    }
    KeUnstackDetachProcess(&apc);

    if (!NT_SUCCESS(st)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
            "[KDRV4MC:TRACE] page alloc pid=%lu st=0x%08X\n", pid, (ULONG)st);
        return st;
    }

    g_trace_page = page;
    g_trace_pid  = pid;
    g_trace_first_results = 0;
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
        "[KDRV4MC:TRACE] page=%p pid=%lu stub_off=0x100 stub_bytes=%zu\n",
        page, pid, sizeof(g_trace_stub));
    return STATUS_SUCCESS;
}

static NTSTATUS KdrvHandleTrace(KDRV4MC_TRACE_PKT *pkt, ULONG_PTR *info)
{
    *info = sizeof(*pkt);
    pkt->visible = 1; /* default: assume visible if we can't test */
    pkt->err     = 0;

    if (pkt->fn_va == 0) { pkt->err = 2; return STATUS_SUCCESS; } /* no fn */

    UNICODE_STRING nextThreadName =
        RTL_CONSTANT_STRING(L"PsGetNextProcessThread");
    PFN_PS_GET_NEXT_PROCESS_THREAD getNextProcessThread =
        (PFN_PS_GET_NEXT_PROCESS_THREAD)MmGetSystemRoutineAddress(
            &nextThreadName);
    if (!getNextProcessThread) {
        pkt->err = 3;
        return STATUS_SUCCESS;
    }

    PEPROCESS proc = NULL;
    NTSTATUS st = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)pkt->pid, &proc);
    if (!NT_SUCCESS(st)) { pkt->err = 4; return STATUS_SUCCESS; }

    ExAcquireFastMutex(&g_trace_mutex);

    st = KdrvTraceEnsurePage(proc, pkt->pid);
    if (!NT_SUCCESS(st)) {
        ExReleaseFastMutex(&g_trace_mutex);
        ObDereferenceObject(proc);
        pkt->err = 5;
        return STATUS_SUCCESS;
    }

    PVOID page = g_trace_page;

    /* Write TraceArg + IntersectQuery into APC page. */
    {
        KAPC_STATE kapc;
        KeStackAttachProcess(proc, &kapc);
        __try {
            PUCHAR b = (PUCHAR)page;
            /* TraceArg */
            *(ULONGLONG *)(b + 0x00) = pkt->fn_va;
            *(ULONGLONG *)(b + 0x08) = pkt->iface_va;
            *(ULONGLONG *)(b + 0x10) = (ULONGLONG)(ULONG_PTR)(b + 0x040);
            *(ULONGLONG *)(b + 0x18) = (ULONGLONG)(ULONG_PTR)(b + 0x080);
            *(UCHAR *)(b + 0x20)     = 0; /* done  = 0 */
            *(UCHAR *)(b + 0x21)     = 0; /* vis   = 0 */
            /* IntersectQuery at +0x040 */
            RtlZeroMemory(b + 0x040, 0x40);
            float *q = (float *)(b + 0x040);
            q[0] = pkt->from[0]; q[1] = pkt->from[1]; q[2] = pkt->from[2];
            q[3] = pkt->to[0];   q[4] = pkt->to[1];   q[5] = pkt->to[2];
            /* flags: INTERSECT_OBJECTS|INTERSECT_HPOLY|IGNORE_NONSOLID */
            *(ULONG *)(b + 0x040 + 0x18) = 0x00000007u;
            /* IntersectInfo at +0x080 */
            RtlZeroMemory(b + 0x080, 0x2C);
        } __except(EXCEPTION_EXECUTE_HANDLER) {
            KeUnstackDetachProcess(&kapc);
            ExReleaseFastMutex(&g_trace_mutex);
            ObDereferenceObject(proc);
            pkt->err = 6;
            return STATUS_SUCCESS;
        }
        KeUnstackDetachProcess(&kapc);
    }

    /* Allocate KAPC and find a live thread to deliver to. */
    PKAPC apc_obj = (PKAPC)KdrvAllocatePool(sizeof(KAPC), 'kpAK');
    if (!apc_obj) {
        ExReleaseFastMutex(&g_trace_mutex);
        ObDereferenceObject(proc);
        pkt->err = 7;
        return STATUS_SUCCESS;
    }

    PVOID stub_va = (PUCHAR)page + 0x100;
    BOOLEAN queued = FALSE;
    ULONG   tid    = 0;
    PETHREAD thr = NULL, prev = NULL;
    while ((thr = getNextProcessThread(proc, prev)) != NULL) {
        if (!PsIsThreadTerminating(thr)) {
            KeInitializeApc(apc_obj, (PKTHREAD)thr,
                OriginalApcEnvironment,
                TraceApcKernelRoutine, NULL,
                (PKNORMAL_ROUTINE)stub_va,
                UserMode, page);
            queued = KeInsertQueueApc(apc_obj, NULL, NULL, IO_NO_INCREMENT);
            if (queued) {
                tid = HandleToUlong(PsGetThreadId(thr));
                ObDereferenceObject(thr);
                break;
            }
        }
        if (prev) ObDereferenceObject(prev);
        prev = thr;
    }
    if (prev && prev != thr) ObDereferenceObject(prev);
    if (thr && !queued)      ObDereferenceObject(thr);

    if (!queued) {
        KdrvFreePool(apc_obj, 'kpAK');
        ExReleaseFastMutex(&g_trace_mutex);
        ObDereferenceObject(proc);
        pkt->err = 8;
        return STATUS_SUCCESS;
    }

    /* Poll done flag for up to 50 ms (100-ns tick units: 500 us per step). */
    ULONGLONG qpc0 = 0, qpcN = 0;
    ULONGLONG t0 = KeQueryInterruptTimePrecise(&qpc0) / 10000ULL; /* ms */
    UCHAR done = 0;
    for (;;) {
        {
            KAPC_STATE kapc;
            KeStackAttachProcess(proc, &kapc);
            __try { done = *(volatile UCHAR *)((PUCHAR)page + 0x20); }
            __except(EXCEPTION_EXECUTE_HANDLER) { done = 0; }
            KeUnstackDetachProcess(&kapc);
        }
        if (done) break;
        ULONGLONG now = KeQueryInterruptTimePrecise(&qpcN) / 10000ULL;
        if (now - t0 >= 50) break; /* 50 ms timeout */
        LARGE_INTEGER delay;
        delay.QuadPart = -5000LL; /* 500 us */
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }

    ULONGLONG elapsed_us = (KeQueryInterruptTimePrecise(&qpcN) - qpc0) / 10ULL;

    if (!done) {
        pkt->err     = 1; /* timeout */
        pkt->visible = 1; /* assume visible on timeout */
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
            "[KDRV4MC:TRACE] timeout pid=%lu tid=%lu fn=0x%llX\n",
            pkt->pid, tid, pkt->fn_va);
    } else {
        KAPC_STATE kapc;
        KeStackAttachProcess(proc, &kapc);
        UCHAR vis = 0;
        __try { vis = *(UCHAR *)((PUCHAR)page + 0x21); }
        __except(EXCEPTION_EXECUTE_HANDLER) { vis = 0; }
        KeUnstackDetachProcess(&kapc);

        pkt->visible     = vis;
        pkt->err         = 0;
        pkt->latency_us  = (elapsed_us > 0xFFFFFFFFULL)
                           ? 0xFFFFFFFFu : (ULONG)elapsed_us;

        if (g_trace_first_results < 5) {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                "[KDRV4MC:TRACE] #%lu page=%p tid=%lu fn=0x%llX vis=%u lat=%luus\n",
                ++g_trace_first_results, page, tid, pkt->fn_va,
                pkt->visible, pkt->latency_us);
        }
    }

    ExReleaseFastMutex(&g_trace_mutex);
    ObDereferenceObject(proc);
    return STATUS_SUCCESS;
}

/* 64 KB diagnostics ring buffer — 32-byte fixed entries */
#define MC_RING_ENTRY_SIZE 32
#define MC_RING_MAX_ENTRIES (KDRV4MC_RING_SIZE / MC_RING_ENTRY_SIZE)
#define MC_LOG_INIT   0
#define MC_LOG_INJECT 1
#define MC_LOG_ERROR  2
#define MC_LOG_SCAN   3  /* diagnostic: scan progress; x=count/index, y=extra */

#pragma pack(push, 1)
typedef struct {
    ULONGLONG ts_ms;
    ULONG     type;
    LONG      status;
    INT32     x, y;
    ULONG     _pad[2];
} MC_RING_ENTRY;
#pragma pack(pop)
static_assert(sizeof(MC_RING_ENTRY) == MC_RING_ENTRY_SIZE, "ring entry size");

static UCHAR       g_ring_buf[KDRV4MC_RING_SIZE];
static volatile LONG g_ring_next = 0;
static KSPIN_LOCK  g_ring_lock;

static VOID KdrvMcRingLog(ULONG type, NTSTATUS st, INT32 x, INT32 y)
{
    KIRQL irql;
    KeAcquireSpinLock(&g_ring_lock, &irql);
    ULONG idx = (ULONG)(ULONG_PTR)g_ring_next % MC_RING_MAX_ENTRIES;
    InterlockedIncrement(&g_ring_next);
    KeReleaseSpinLock(&g_ring_lock, irql);

    MC_RING_ENTRY *e = (MC_RING_ENTRY *)(g_ring_buf + idx * MC_RING_ENTRY_SIZE);
    ULONGLONG qpc = 0;
    e->ts_ms  = KeQueryInterruptTimePrecise(&qpc) / 10000ULL;
    e->type   = type;
    e->status = st;
    e->x       = x;
    e->y       = y;
    e->_pad[0] = 0;
    e->_pad[1] = 0;
}

/*
 * KdrvMcFindService — locate MouseClassServiceCallback via CONNECT_DATA.
 *
 * Strategy (device-stack walk):
 *  1. ObReferenceObjectByName(\Driver\MouClass) — kept alive during entire scan
 *     so ClassDeviceObject can be validated via DriverObject pointer comparison.
 *     This is the key fix: ClassDeviceObject in CONNECT_DATA may be a device object
 *     NOT returned by IoEnumerateDeviceObjectList (mouclass creates secondary class
 *     devices not always in the driver's main device list), so we validate by
 *     DriverObject ownership rather than by exact pointer match.
 *  2. IoEnumerateDeviceObjectList on mouDrv to reach the class-device set;
 *     IoGetLowerDeviceObject on each class device to reach the port device.
 *  3. At each hop, scan DeviceExtension[0..0x1000) for CONNECT_DATA pair:
 *       slot[0] = ClassDeviceObject: non-null, 8-byte aligned,
 *                 DeviceType == FILE_DEVICE_MOUSE (0x0F),
 *                 DriverObject == mouDrv (strict ownership).
 *       slot[1] = ClassService: within mouclass driver image range.
 *     Optional: validate NumberOfButtons (+0x14) and SampleRate (+0x16);
 *               read UnitId (+0x20) from extended layout if present.
 *  4. On success: reference ClassDeviceObject and port device; cache all.
 *  5. Log each hop (driver name hash + depth) and final result in ring.
 */
static NTSTATUS KdrvMcFindService(void)
{
    NTSTATUS result = STATUS_NOT_FOUND;

    /* Get mouclass driver — keep referenced until after scan for DriverObject check */
    UNICODE_STRING mouclassName = RTL_CONSTANT_STRING(L"\\Driver\\MouClass");
    PDRIVER_OBJECT mouDrv = NULL;
    NTSTATUS st = ObReferenceObjectByName(&mouclassName, OBJ_CASE_INSENSITIVE, NULL, 0,
        *IoDriverObjectType, KernelMode, NULL, (PVOID *)&mouDrv);
    if (!NT_SUCCESS(st)) {
        KdrvMcRingLog(MC_LOG_INIT, st, 0, 0);
        return st;
    }

    PVOID mcBase = mouDrv->DriverStart;
    ULONG mcSize = mouDrv->DriverSize;

    PDEVICE_OBJECT mcDevList[16] = {};
    ULONG mcDevCount = 0;
    IoEnumerateDeviceObjectList(mouDrv, mcDevList, sizeof(mcDevList), &mcDevCount);

    /* SCAN[0]: status=devCount, x=mcBase_low32, y=mcSize */
    KdrvMcRingLog(MC_LOG_SCAN, (LONG)mcDevCount, (INT32)(ULONG_PTR)mcBase, (INT32)mcSize);

    if (mcDevCount == 0) {
        ObDereferenceObject(mouDrv);
        KdrvMcRingLog(MC_LOG_INIT, STATUS_NOT_FOUND, 0, 0);
        return STATUS_NOT_FOUND;
    }

    for (ULONG m = 0; m < mcDevCount && m < 16 && result != STATUS_SUCCESS; m++) {
        PDEVICE_OBJECT mcDev = mcDevList[m];
        if (!mcDev) continue;

        PDEVICE_OBJECT lower = IoGetLowerDeviceObject(mcDev);
        for (ULONG depth = 0; lower && depth < 5 && result != STATUS_SUCCESS; depth++) {
            /* Encode first 4 chars of driver name stem (after "\Driver\") for ring */
            INT32 drvHash = 0;
            __try {
                PUNICODE_STRING dn = &lower->DriverObject->DriverName;
                if (dn->Buffer && dn->Length > 16) {
                    ULONG start = 8; /* skip "\Driver\" (8 wchars) */
                    ULONG end   = min(start + 4, (ULONG)(dn->Length / sizeof(WCHAR)));
                    for (ULONG ci = start; ci < end; ci++)
                        drvHash = (drvHash << 8) | (dn->Buffer[ci] & 0xFF);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}

            PVOID ext = lower->DeviceExtension;
            BOOLEAN foundInThisHop = FALSE;

            if (ext) {
                __try {
                    for (ULONG off = 0;
                         off + 2 * sizeof(ULONG_PTR) <= 0x1000 && !foundInThisHop;
                         off += sizeof(ULONG_PTR))
                    {
                        ULONG_PTR *slot = (ULONG_PTR *)((PUCHAR)ext + off);
                        ULONG_PTR devPtr = slot[0];

                        /* Must be non-null and 8-byte aligned */
                        if (!devPtr || (devPtr & 7)) continue;

                        /* Validate ClassDeviceObject by type and driver ownership.
                         * This catches devices not in mcDevList (secondary class devs). */
                        PDEVICE_OBJECT candidate = (PDEVICE_OBJECT)devPtr;
                        if (candidate->DeviceType != FILE_DEVICE_MOUSE) continue;
                        if (candidate->DriverObject != mouDrv) continue;

                        /* Validate ClassService falls within mouclass image */
                        ULONG_PTR svc = slot[1];
                        BOOLEAN svcOk;
                        if (mcBase && mcSize) {
                            svcOk = (svc > (ULONG_PTR)mcBase &&
                                     svc < (ULONG_PTR)mcBase + mcSize);
                        } else {
                            svcOk = (svc > 0xFFFF000000000000ULL && (svc & 3) == 0);
                        }
                        if (!svcOk) continue;

                        /* Optional: sanity-check NumberOfButtons (+0x14) and SampleRate (+0x16).
                         * Rejects false positives that share DriverObject but are unrelated. */
                        if (off + 0x18 <= 0x1000) {
                            USHORT nBtn = *(USHORT *)((PUCHAR)ext + off + 0x14);
                            USHORT sr   = *(USHORT *)((PUCHAR)ext + off + 0x16);
                            if (nBtn > 32 || sr > 1000) continue;
                        }

                        /* Optional: read UnitId from extended layout (+0x20) */
                        USHORT unitId = 0;
                        if (off + 0x22 <= 0x1000) {
                            unitId = *(USHORT *)((PUCHAR)ext + off + 0x20);
                            if (unitId >= 32) unitId = 0;
                        }

                        /* FOUND — reference ClassDeviceObject and port device */
                        ObReferenceObject(candidate);
                        ObReferenceObject(lower);

                        g_mc_device   = candidate;
                        g_mc_port_dev = lower;
                        g_mc_service  = (PSERVICE_CALLBACK_ROUTINE)svc;
                        g_mc_unit_id  = unitId;
                        result        = STATUS_SUCCESS;
                        foundInThisHop = TRUE;

                        /* SCAN_HIT: status=offset, x=depth|drvHash<<8, y=svc_low16|unitId<<16 */
                        KdrvMcRingLog(MC_LOG_SCAN, (LONG)off,
                                      (INT32)((ULONG)depth | ((ULONG)drvHash << 8)),
                                      (INT32)(((ULONG)(ULONG_PTR)svc & 0xFFFF) |
                                              ((ULONG)unitId << 16)));
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER) {}
            }

            if (!foundInThisHop) {
                /* SCAN_MISS: x=drvHash, y=depth */
                KdrvMcRingLog(MC_LOG_ERROR, STATUS_NOT_FOUND, drvHash, (INT32)depth);
            }

            /* Step to next lower device; always release IoGetLowerDeviceObject ref.
             * g_mc_port_dev holds its own separate ObReferenceObject ref. */
            PDEVICE_OBJECT next = (result == STATUS_SUCCESS)
                ? NULL : IoGetLowerDeviceObject(lower);
            ObDereferenceObject(lower);
            lower = next;
        }
        if (lower) ObDereferenceObject(lower);
    }

    /* Deref all enumerated mouclass devices and mouDrv */
    for (ULONG m = 0; m < mcDevCount && m < 16; m++)
        if (mcDevList[m]) ObDereferenceObject(mcDevList[m]);
    ObDereferenceObject(mouDrv);

    KdrvMcRingLog(MC_LOG_INIT, result, 0, 0);
    return result;
}

/* Lazy init wrapper — retries on failure so hot-plug/late-load is handled naturally. */
static VOID KdrvMcEnsureInit(void)
{
    if (g_mc_init_done) return;
    ExAcquireFastMutex(&g_mc_init_mtx);
    if (!g_mc_init_done) {
        NTSTATUS st = KdrvMcFindService();
        if (NT_SUCCESS(st))
            g_mc_init_done = 1;
        /* On failure leave g_mc_init_done = 0 so the next inject call retries */
    }
    ExReleaseFastMutex(&g_mc_init_mtx);
}

/* =========================================================================
 * Device / symlink helpers
 * ======================================================================= */

static BOOLEAN KdrvAliasTargetsDevice(PCWSTR aliasPath, PDEVICE_OBJECT expected)
{
    UNICODE_STRING alias;
    PFILE_OBJECT fileObject = NULL;
    PDEVICE_OBJECT target = NULL;
    RtlInitUnicodeString(&alias, aliasPath);
    NTSTATUS status = IoGetDeviceObjectPointer(&alias, FILE_READ_ATTRIBUTES,
        &fileObject, &target);
    if (!NT_SUCCESS(status)) return FALSE;
    BOOLEAN matches = target == expected;
    ObDereferenceObject(fileObject);
    return matches;
}

static VOID KdrvDeleteAliasIfOwned(PCWSTR aliasPath, PDEVICE_OBJECT expected)
{
    if (!expected || !KdrvAliasTargetsDevice(aliasPath, expected)) return;
    UNICODE_STRING alias;
    RtlInitUnicodeString(&alias, aliasPath);
    NTSTATUS status = IoDeleteSymbolicLink(&alias);
    DbgPrint("[KDRV4MC] unload alias=%ws owned=yes delete=0x%08X\n", aliasPath, status);
}

/* =========================================================================
 * DriverEntry / RealInit
 * ======================================================================= */

NTSTATUS DriverDispatch(PDEVICE_OBJECT DeviceObject, PIRP Irp);
VOID DriverUnloadDummy(PDRIVER_OBJECT DriverObject);
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);
static NTSTATUS RealInit(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);
static NTSTATUS KdrvFindMappedBase(PVOID *pBase, PULONG pSize);

static NTSTATUS RealInit(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    NTSTATUS status;
    PDEVICE_OBJECT deviceObject = NULL;

    PVOID imageBase = g_MappedBase ? g_MappedBase : DriverObject->DriverStart;
    ULONG imageSize = g_MappedBase ? g_MappedSize : 0;
    if (!imageBase) {
        DbgPrint("[KDRV4MC] RealInit: no image base build=%lu\n", KDRV_BUILD_ID);
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    if (!imageSize && !NT_SUCCESS(KdrvGetImageSize(imageBase, &imageSize))) {
        DbgPrint("[KDRV4MC] image headers invalid build=%lu base=%p\n",
            KDRV_BUILD_ID, imageBase);
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    g_DriverTextFnv = KdrvFnv1aTextSection(imageBase, imageSize);
    if (!g_DriverTextFnv) {
        DbgPrint("[KDRV4MC] .text fnv failed build=%lu base=%p size=0x%lX\n",
            KDRV_BUILD_ID, imageBase, imageSize);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    static const WCHAR kDeviceName[] = L"\\Device\\Kdrv4Mc";
    static const WCHAR kSymLink[]    = L"\\DosDevices\\Kdrv4Mc";

    UNICODE_STRING deviceName, symLink;
    RtlInitUnicodeString(&deviceName, kDeviceName);

    status = IoCreateDevice(DriverObject, 0, &deviceName,
        FILE_DEVICE_UNKNOWN, 0, FALSE, &deviceObject);
    if (status == STATUS_OBJECT_NAME_COLLISION) {
        DbgPrint("[KDRV4MC] dual_load_guard build=%lu already_loaded\n", KDRV_BUILD_ID);
        return STATUS_DEVICE_BUSY;
    }
    if (!NT_SUCCESS(status)) {
        DbgPrint("[KDRV4MC] FATAL IoCreateDevice name=%wZ status=0x%08X\n",
            &deviceName, status);
        return status;
    }
    DbgPrint("[KDRV4MC] IoCreateDevice OK build=%lu name=%wZ base=%p image=0x%lX fnv=0x%08X\n",
        KDRV_BUILD_ID, &deviceName, imageBase, imageSize, g_DriverTextFnv);

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DriverDispatch;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DriverDispatch;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DriverDispatch;
    DriverObject->DriverUnload                         = DriverUnloadDummy;
    DriverObject->Flags |= DO_BUFFERED_IO;
    g_DriverObject     = DriverObject;
    g_KdrvDeviceObject = deviceObject;
    g_DriverBase       = imageBase;
    g_DriverSize       = imageSize;
    KeInitializeSpinLock(&g_pid_lock);
    KeInitializeSpinLock(&g_ring_lock);
    ExInitializeFastMutex(&g_mc_init_mtx);
    ExInitializeFastMutex(&g_trace_mutex);

    RtlInitUnicodeString(&symLink, kSymLink);
    IoDeleteSymbolicLink(&symLink);
    status = IoCreateSymbolicLink(&symLink, &deviceName);
    if (!NT_SUCCESS(status)) {
        DbgPrint("[KDRV4MC] FATAL symlink name=%wZ status=0x%08X\n", &symLink, status);
        IoDeleteDevice(deviceObject);
        g_KdrvDeviceObject = NULL;
        return status;
    }

    deviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    DbgPrint("[KDRV4MC] ready build=%lu device=%wZ symlink=%wZ\n",
        KDRV_BUILD_ID, &deviceName, &symLink);
    return STATUS_SUCCESS;
}

static NTSTATUS KdrvFindMappedBase(PVOID *pBase, PULONG pSize)
{
    ULONG_PTR addr = (ULONG_PTR)DriverEntry & ~(ULONG_PTR)0xFFF;
    ULONG i;
    for (i = 0; i <= 0x40; i++, addr -= 0x1000) {
        if (!MmIsAddressValid((PVOID)addr)) continue;
        __try {
            PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)addr;
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) continue;
            if (dos->e_lfanew < (LONG)sizeof(IMAGE_DOS_HEADER) || dos->e_lfanew > 0x400) continue;
            PVOID ntAddr = (PVOID)(addr + (ULONG_PTR)dos->e_lfanew);
            if (!MmIsAddressValid(ntAddr)) continue;
            PIMAGE_NT_HEADERS64 nt = (PIMAGE_NT_HEADERS64)ntAddr;
            if (nt->Signature != IMAGE_NT_SIGNATURE ||
                nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) continue;
            ULONG imageSize = nt->OptionalHeader.SizeOfImage;
            if (imageSize < 0x1000 || imageSize > 0x40000000) continue;
            if ((ULONG_PTR)DriverEntry - addr >= imageSize) continue;
            *pBase = (PVOID)addr;
            *pSize = imageSize;
            return STATUS_SUCCESS;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    DbgPrint("[KDRV4MC] KdrvFindMappedBase: scan exhausted build=%lu\n", KDRV_BUILD_ID);
    return STATUS_INVALID_IMAGE_FORMAT;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    /* PassAllocationPtr — arg1 is page-aligned and starts with MZ */
    if (DriverObject != NULL &&
        ((ULONG_PTR)DriverObject & 0xFFF) == 0 &&
        MmIsAddressValid(DriverObject) &&
        ((PIMAGE_DOS_HEADER)DriverObject)->e_magic == IMAGE_DOS_SIGNATURE)
    {
        PVOID base = (PVOID)DriverObject;
        PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)base;
        if (dos->e_lfanew < (LONG)sizeof(IMAGE_DOS_HEADER) || dos->e_lfanew > 0x400)
            return STATUS_INVALID_IMAGE_FORMAT;
        PVOID ntAddr = (PVOID)((PUCHAR)base + dos->e_lfanew);
        if (!MmIsAddressValid(ntAddr)) return STATUS_INVALID_IMAGE_FORMAT;
        PIMAGE_NT_HEADERS64 nt = (PIMAGE_NT_HEADERS64)ntAddr;
        if (nt->Signature != IMAGE_NT_SIGNATURE ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
            return STATUS_INVALID_IMAGE_FORMAT;
        ULONG imageSize = nt->OptionalHeader.SizeOfImage;
        if (imageSize < 0x1000 || imageSize > 0x40000000) return STATUS_INVALID_IMAGE_FORMAT;
        g_MappedBase = base;
        g_MappedSize = imageSize;
        DbgPrint("[KDRV4MC] PassAllocationPtr base=%p size=0x%lX build=%lu\n",
            base, imageSize, KDRV_BUILD_ID);
        UNICODE_STRING driverName;
        RtlInitUnicodeString(&driverName, L"\\Driver\\Kdrv4Mc");
        return IoCreateDriver(&driverName, RealInit);
    }

    /* NULL arg — default kdmapper path */
    if (DriverObject == NULL || RegistryPath == NULL) {
        NTSTATUS st = KdrvFindMappedBase(&g_MappedBase, &g_MappedSize);
        if (!NT_SUCCESS(st)) {
            DbgPrint("[KDRV4MC] DriverEntry: PE scan failed build=%lu\n", KDRV_BUILD_ID);
            return st;
        }
        DbgPrint("[KDRV4MC] DriverEntry mapped scan base=%p size=0x%lX build=%lu\n",
            g_MappedBase, g_MappedSize, KDRV_BUILD_ID);
        UNICODE_STRING driverName;
        RtlInitUnicodeString(&driverName, L"\\Driver\\Kdrv4Mc");
        return IoCreateDriver(&driverName, RealInit);
    }

    return RealInit(DriverObject, RegistryPath);
}

/* =========================================================================
 * IOCTL dispatch
 * ======================================================================= */

static NTSTATUS HandleIoctl(PIO_STACK_LOCATION stack, PIRP Irp, ULONG_PTR *information)
{
    NTSTATUS status = STATUS_SUCCESS;
    PVOID inputBuffer = Irp->AssociatedIrp.SystemBuffer;
    ULONG inputSize  = stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outputSize = stack->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG ioctl      = stack->Parameters.DeviceIoControl.IoControlCode;

    if (inputBuffer == NULL) return STATUS_INVALID_PARAMETER;

    /* ---- GET_VERSION (own buffer layout, not KDRV_CMD) ---- */
    if (ioctl == IOCTL_KDRV_GET_VERSION) {
        if (inputSize  < sizeof(KDRV_VERSION_INFO) ||
            outputSize < sizeof(KDRV_VERSION_INFO)) return STATUS_BUFFER_TOO_SMALL;
        KDRV_VERSION_INFO *version = (KDRV_VERSION_INFO *)inputBuffer;
        RtlZeroMemory(version, sizeof(*version));
        version->struct_size = sizeof(*version);
        version->build_id    = KDRV_BUILD_ID;
        static const CHAR hex[] = "0123456789abcdef";
        for (int _i = 0; _i < 8; _i++)
            version->text_hash[_i] = hex[(g_DriverTextFnv >> ((7 - _i) * 4)) & 0xF];
        /* text_hash[8..64] already zeroed by RtlZeroMemory */
        *information = sizeof(*version);
        DbgPrint("[KDRV4MC] GET_VERSION build=%lu fnv=0x%08X hash=%s\n",
            version->build_id, g_DriverTextFnv, version->text_hash);
        return STATUS_SUCCESS;
    }

    /* ---- RING_DUMP (variable output, not KDRV_CMD) — debug only ---- */
#ifdef KDRV_DEBUG
    if (ioctl == IOCTL_KDRV4MC_RING_DUMP) {
        ULONG hdrSize    = offsetof(KDRV4MC_RING_DUMP, data);
        if (outputSize < hdrSize) return STATUS_BUFFER_TOO_SMALL;

        ULONG totalEntries = (ULONG)min(
            (ULONG)(ULONG_PTR)abs((LONG)g_ring_next),
            (ULONG)MC_RING_MAX_ENTRIES);
        ULONG ringBytes  = totalEntries * MC_RING_ENTRY_SIZE;
        ULONG dataFit    = outputSize > hdrSize ? outputSize - hdrSize : 0;
        ULONG copyBytes  = min(dataFit, ringBytes);

        KDRV4MC_RING_DUMP *out = (KDRV4MC_RING_DUMP *)inputBuffer;
        out->valid_bytes = ringBytes;
        out->_pad        = 0;
        if (copyBytes > 0)
            RtlCopyMemory(out->data, g_ring_buf, copyBytes);
        *information = hdrSize + copyBytes;
        return STATUS_SUCCESS;
    }
#endif /* KDRV_DEBUG */

    /* ---- TRACE (IntersectSegment via APC) — debug only ---- */
#ifdef KDRV_DEBUG
    if (ioctl == IOCTL_KDRV4MC_TRACE) {
        if (inputSize  < sizeof(KDRV4MC_TRACE_PKT) ||
            outputSize < sizeof(KDRV4MC_TRACE_PKT))
            return STATUS_BUFFER_TOO_SMALL;
        return KdrvHandleTrace((KDRV4MC_TRACE_PKT *)inputBuffer, information);
    }
#endif /* KDRV_DEBUG */

    /* ---- INJECT (own buffer layout, not KDRV_CMD) ---- */
    if (ioctl == IOCTL_KDRV4MC_INJECT) {
        if (inputSize  < sizeof(KDRV4MC_INJECT) ||
            outputSize < sizeof(KDRV4MC_INJECT))
            return STATUS_BUFFER_TOO_SMALL;

        KDRV4MC_INJECT *inj = (KDRV4MC_INJECT *)inputBuffer;
        *information = sizeof(KDRV4MC_INJECT);

        KdrvMcEnsureInit();

        if (!g_mc_service || !g_mc_device) {
            DbgPrint("[KDRV4MC] INJECT: service not available\n");
            KdrvMcRingLog(MC_LOG_ERROR, STATUS_NOT_FOUND, 0, 0);
            inj->status = STATUS_NOT_FOUND;
            return STATUS_SUCCESS;
        }
        if (inj->count == 0 || inj->count > KDRV4MC_MAX_MOVES) {
            inj->status = STATUS_INVALID_PARAMETER;
            return STATUS_SUCCESS;
        }

        /* valida botões antes de injetar qualquer coisa */
        for (ULONG i = 0; i < inj->count; i++) {
            if (inj->moves[i].buttons & ~(USHORT)0x003Fu) {
                inj->status = STATUS_INVALID_PARAMETER;
                return STATUS_SUCCESS;
            }
        }

        for (ULONG i = 0; i < inj->count; i++) {
            MOUSE_INPUT_DATA data = {};
            data.UnitId           = g_mc_unit_id;
            data.Flags            = MOUSE_MOVE_RELATIVE;  /* explícito */
            data.LastX            = inj->moves[i].dx;
            data.LastY            = inj->moves[i].dy;
            data.ButtonFlags      = inj->moves[i].buttons;
            data.ButtonData       = 0;                    /* explícito */
            data.ExtraInformation = 0;                    /* explícito */
            ULONG consumed        = 0;
            g_mc_service(g_mc_device, &data, &data + 1, &consumed);
            KdrvMcRingLog(MC_LOG_INJECT, STATUS_SUCCESS,
                inj->moves[i].dx, inj->moves[i].dy);
        }
        inj->status = STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }

    /* ---- BATCH READ ---- */
    if (ioctl == IOCTL_KDRV_BATCH_READ) {
        if (inputSize  < sizeof(KDRV_BATCH_CMD) ||
            outputSize < sizeof(KDRV_BATCH_CMD))
            return STATUS_BUFFER_TOO_SMALL;
        KDRV_BATCH_CMD *bc = (KDRV_BATCH_CMD *)inputBuffer;
        *information = sizeof(KDRV_BATCH_CMD);
        if (bc->count == 0 || bc->count > KDRV_BATCH_MAX) {
            bc->fail_mask = ~0ULL; return STATUS_SUCCESS;
        }
        bc->fail_mask = 0;
        for (ULONG i = 0; i < bc->count; i++) {
            KDRV_BATCH_DESC *d = &bc->desc[i];
            if (d->size == 0 || (ULONG)d->data_off + d->size > sizeof(bc->data) ||
                d->pid == 0 || !IsPidAllowed(d->pid) || d->addr < 0x10000) {
                bc->fail_mask |= (1ULL << i); continue;
            }
            PEPROCESS proc = NULL;
            if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)d->pid, &proc))) {
                bc->fail_mask |= (1ULL << i); continue;
            }
            PVOID tmp = KdrvAllocatePool(d->size, 'bBKK');
            if (!tmp) { ObDereferenceObject(proc); bc->fail_mask |= (1ULL << i); continue; }
            {
                KAPC_STATE apc; MM_COPY_ADDRESS sa = {0}; SIZE_T got = 0;
                sa.VirtualAddress = (PVOID)(ULONG_PTR)d->addr;
                KeStackAttachProcess(proc, &apc);
                NTSTATUS st = MmCopyMemory(tmp, sa, d->size, MM_COPY_MEMORY_VIRTUAL, &got);
                KeUnstackDetachProcess(&apc);
                if (NT_SUCCESS(st) && got == d->size)
                    RtlCopyMemory(bc->data + d->data_off, tmp, d->size);
                else
                    bc->fail_mask |= (1ULL << i);
            }
            KdrvFreePool(tmp, 'bBKK');
            ObDereferenceObject(proc);
        }
        return STATUS_SUCCESS;
    }

    /* ---- All other IOCTLs use KDRV_CMD ---- */
    if (inputSize  < sizeof(KDRV_CMD) ||
        outputSize < sizeof(KDRV_CMD))
        return STATUS_BUFFER_TOO_SMALL;

    KDRV_CMD *cmd = (KDRV_CMD *)inputBuffer;
    *information  = sizeof(KDRV_CMD);

    switch (ioctl) {

    case IOCTL_KDRV_PING:
        cmd->base       = (ULONGLONG)g_DriverBase;
        cmd->image_size = g_DriverSize;
        cmd->status     = STATUS_SUCCESS;
        break;

    case IOCTL_KDRV_READ: {
        DbgPrint("[KDRV4MC] READ pid=%lu src=0x%llx size=%llu\n",
            cmd->pid, cmd->src, cmd->size);
        if (cmd->pid == 0) { cmd->status = STATUS_INVALID_PARAMETER; break; }
        if (!IsPidAllowed(cmd->pid)) { cmd->status = STATUS_ACCESS_DENIED; break; }
        if (cmd->size == 0 || cmd->size > sizeof(cmd->reserved)) {
            cmd->status = STATUS_INVALID_BUFFER_SIZE; break; }
        if (cmd->src == 0 || cmd->src >= 0x7FFFFFFF0000ULL) {
            cmd->status = STATUS_INVALID_ADDRESS; break; }

        PEPROCESS targetProcess = NULL;
        status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)cmd->pid, &targetProcess);
        if (!NT_SUCCESS(status)) { cmd->status = STATUS_NOT_FOUND; break; }

        PVOID kernelBuffer = KdrvAllocatePool((SIZE_T)cmd->size, 'vrDK');
        if (!kernelBuffer) {
            ObDereferenceObject(targetProcess);
            cmd->status = STATUS_INSUFFICIENT_RESOURCES; break;
        }

        {
            KAPC_STATE apc;
            MM_COPY_ADDRESS sa = { 0 };
            SIZE_T got = 0;
            sa.VirtualAddress = (PVOID)cmd->src;
            KeStackAttachProcess(targetProcess, &apc);
            __try { ProbeForRead((PVOID)cmd->src, (SIZE_T)cmd->size, 1); }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                KeUnstackDetachProcess(&apc);
                KdrvFreePool(kernelBuffer, 'vrDK');
                ObDereferenceObject(targetProcess);
                cmd->status = STATUS_ACCESS_VIOLATION; break;
            }
            status = MmCopyMemory(kernelBuffer, sa, (SIZE_T)cmd->size, MM_COPY_MEMORY_VIRTUAL, &got);
            KeUnstackDetachProcess(&apc);
            if (got > 0) {
                __try { RtlCopyMemory(cmd->reserved, kernelBuffer, got); }
                __except (EXCEPTION_EXECUTE_HANDLER) { status = STATUS_ACCESS_VIOLATION; }
                if (NT_SUCCESS(status) && got != (SIZE_T)cmd->size)
                    status = STATUS_PARTIAL_COPY;
            }
        }

        KdrvFreePool(kernelBuffer, 'vrDK');
        ObDereferenceObject(targetProcess);
        cmd->status = status;
        break;
    }

    case IOCTL_KDRV_REGISTER_PID:
        if (cmd->pid == 0) { cmd->status = STATUS_INVALID_PARAMETER; break; }
        cmd->status = RegisterPid(cmd->pid);
        break;

    case IOCTL_KDRV_BASE: {
        if (cmd->pid == 0) { cmd->status = STATUS_INVALID_PARAMETER; break; }
        PEPROCESS targetProcess = NULL;
        status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)cmd->pid, &targetProcess);
        if (!NT_SUCCESS(status)) { cmd->status = STATUS_NOT_FOUND; break; }
        cmd->base = (ULONGLONG)(ULONG_PTR)PsGetProcessSectionBaseAddress(targetProcess);
        ObDereferenceObject(targetProcess);
        cmd->status = cmd->base ? STATUS_SUCCESS : STATUS_INVALID_ADDRESS;
        break;
    }

    case IOCTL_KDRV_MODULES: {
        if (cmd->pid == 0) { cmd->status = STATUS_INVALID_PARAMETER; break; }
        PEPROCESS targetProcess = NULL;
        status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)cmd->pid, &targetProcess);
        if (!NT_SUCCESS(status)) { cmd->status = STATUS_NOT_FOUND; break; }

        MOD_ENTRY *out     = (MOD_ENTRY *)cmd->reserved;
        ULONG max_entries  = (sizeof(KDRV_CMD) - offsetof(KDRV_CMD, reserved)) / sizeof(MOD_ENTRY);
        ULONG n = 0;
        {
            KAPC_STATE apc;
            KeStackAttachProcess(targetProcess, &apc);
            __try {
                K_PEB *peb = (K_PEB *)PsGetProcessPeb(targetProcess);
                if (peb && peb->Ldr) {
                    K_PEB_LDR_DATA *ldr = (K_PEB_LDR_DATA *)peb->Ldr;
                    LIST_ENTRY *head = &ldr->InMemoryOrderModuleList;
                    for (LIST_ENTRY *e = head->Flink; e != head && n < max_entries; e = e->Flink) {
                        K_LDR_DATA_TABLE_ENTRY *ent = CONTAINING_RECORD(
                            e, K_LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
                        if (!ent->DllBase || ent->DllBase < (PVOID)0x10000 ||
                            ent->SizeOfImage == 0) continue;
                        if (!ent->BaseDllName.Buffer ||
                            ent->BaseDllName.Length == 0 ||
                            ent->BaseDllName.Length > 0x200) continue;
                        out[n].base = (ULONGLONG)(ULONG_PTR)ent->DllBase;
                        out[n].size = ent->SizeOfImage;
                        RtlZeroMemory(out[n].name, 64);
                        ULONG len = (ent->BaseDllName.Length < 128)
                            ? ent->BaseDllName.Length / sizeof(WCHAR) : 63;
                        for (ULONG i = 0; i < len; i++)
                            out[n].name[i] = (CHAR)ent->BaseDllName.Buffer[i];
                        n++;
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { status = GetExceptionCode(); }
            KeUnstackDetachProcess(&apc);
        }
        ObDereferenceObject(targetProcess);
        cmd->status  = status;
        cmd->status2 = n;
        break;
    }

    case IOCTL_KDRV_HASH_MODULE_TEXT: {
        if (cmd->pid == 0 || cmd->src == 0 || cmd->size == 0 || cmd->size > 0x20000000) {
            cmd->status = STATUS_INVALID_PARAMETER; break;
        }
        PEPROCESS targetProcess = NULL;
        status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)cmd->pid, &targetProcess);
        if (!NT_SUCCESS(status)) { cmd->status = STATUS_NOT_FOUND; break; }
        PVOID kernelBuffer = KdrvAllocatePool((ULONG)cmd->size, 'txDK');
        if (!kernelBuffer) {
            ObDereferenceObject(targetProcess);
            cmd->status = STATUS_INSUFFICIENT_RESOURCES; break;
        }
        {
            KAPC_STATE apc;
            KeStackAttachProcess(targetProcess, &apc);
            __try { RtlCopyMemory(kernelBuffer, (PVOID)(ULONG_PTR)cmd->src, (ULONG)cmd->size);
                    status = STATUS_SUCCESS; }
            __except (EXCEPTION_EXECUTE_HANDLER) { status = STATUS_ACCESS_VIOLATION; }
            KeUnstackDetachProcess(&apc);
        }
        if (NT_SUCCESS(status)) {
            CHAR hashBuf[65] = {};
            status = KdrvHashImageText(kernelBuffer, (ULONG)cmd->size, hashBuf);
            if (NT_SUCCESS(status)) RtlCopyMemory(cmd->reserved, hashBuf, 65);
        }
        KdrvFreePool(kernelBuffer, 'txDK');
        ObDereferenceObject(targetProcess);
        cmd->status = status;
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    return status;
}

NTSTATUS DriverDispatch(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    KdrvLogPoolCount();
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR information = 0;

    switch (stack->MajorFunction) {
    case IRP_MJ_CREATE:
    case IRP_MJ_CLOSE:
        status = STATUS_SUCCESS; break;
    case IRP_MJ_DEVICE_CONTROL:
        status = HandleIoctl(stack, Irp, &information); break;
    default:
        status = STATUS_INVALID_DEVICE_REQUEST; break;
    }

    Irp->IoStatus.Status      = status;
    Irp->IoStatus.Information = information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

VOID DriverUnloadDummy(PDRIVER_OBJECT DriverObject)
{
    PDEVICE_OBJECT device = g_KdrvDeviceObject;
    if (!device && DriverObject) device = DriverObject->DeviceObject;
    KdrvDeleteAliasIfOwned(L"\\DosDevices\\Kdrv4Mc", device);
    if (device) IoDeleteDevice(device);
    if (DriverObject == g_DriverObject) {
        g_KdrvDeviceObject = NULL;
        g_DriverObject     = NULL;
        g_DriverBase       = NULL;
        g_DriverSize       = 0;
        /* Release references held on the port device and mouclass class device */
        PDEVICE_OBJECT portDev  = (PDEVICE_OBJECT)InterlockedExchangePointer(
                                      (volatile PVOID *)&g_mc_port_dev, NULL);
        PDEVICE_OBJECT classDev = (PDEVICE_OBJECT)InterlockedExchangePointer(
                                      (volatile PVOID *)&g_mc_device,   NULL);
        g_mc_service  = NULL;
        g_mc_unit_id  = 0;
        if (portDev)  ObDereferenceObject(portDev);
        if (classDev) ObDereferenceObject(classDev);
        RtlZeroMemory(g_DriverTextSha256, sizeof(g_DriverTextSha256));
    }
}
