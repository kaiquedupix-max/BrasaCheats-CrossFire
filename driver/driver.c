#include <ntdef.h>
#include <ntifs.h>
#include <ntddkbd.h>
#include <ntimage.h>
#include <bcrypt.h>
#include <stddef.h>
#include "../shared/kdrv_shared.h"

static_assert(IOCTL_KDRV_PING == 0x222000, "ping ioctl mismatch");
static_assert(IOCTL_KDRV_MODULES == 0x222010, "modules ioctl mismatch");
static_assert(IOCTL_KDRV_GET_VERSION == 0x222018, "version ioctl mismatch");
static_assert(IOCTL_KDRV_HASH_MODULE_TEXT == 0x22201C, "hash_module_text ioctl mismatch");

PVOID PsGetProcessSectionBaseAddress(_In_ PEPROCESS Process);
PVOID PsGetProcessPeb(_In_ PEPROCESS Process);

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

static BOOLEAN KdrvValidUserRange(PVOID address, SIZE_T size)
{
	const ULONG_PTR start = (ULONG_PTR)address;
	const ULONG_PTR last_user = 0x00007FFFFFFFFFFFULL;
	return address != NULL &&
		size != 0 &&
		start >= 0x10000 &&
		start <= last_user &&
		size - 1 <= last_user - start;
}

// Called only while attached to the target process. MmCopyMemory reports an
// invalid or concurrently unmapped user page instead of dereferencing it in
// kernel mode.
static NTSTATUS KdrvCopyAttachedUserMemory(
	PVOID source, PVOID destination, SIZE_T size)
{
	if (!destination || !size || !KdrvValidUserRange(source, size))
		return STATUS_INVALID_ADDRESS;

	MM_COPY_ADDRESS address = { 0 };
	SIZE_T copied = 0;
	address.VirtualAddress = source;
	NTSTATUS status = MmCopyMemory(
		destination, address, size, MM_COPY_MEMORY_VIRTUAL, &copied);
	if (!NT_SUCCESS(status)) return status;
	return copied == size ? STATUS_SUCCESS : STATUS_PARTIAL_COPY;
}

PDRIVER_OBJECT g_DriverObject = NULL;
PVOID g_DriverBase = NULL;
SIZE_T g_DriverSize = 0;
static PDEVICE_OBJECT g_KdrvDeviceObject = NULL;
static ULONG g_DriverTextFnv = 0;
/* Filled by DriverEntry before IoCreateDriver; RealInit reads these for the mapped-path base. */
static PVOID g_MappedBase = NULL;
static ULONG g_MappedSize = 0;
static volatile LONG g_pool_live_allocations;
static volatile LONG64 g_pool_last_log_ms;

static PVOID KdrvAllocatePool(SIZE_T size,ULONG tag)
{
    PVOID allocation=ExAllocatePool2(POOL_FLAG_NON_PAGED,size,tag);
    if(allocation) InterlockedIncrement(&g_pool_live_allocations);
    return allocation;
}

static VOID KdrvFreePool(PVOID allocation,ULONG tag)
{
    if(!allocation) return;
    ExFreePoolWithTag(allocation,tag);
    InterlockedDecrement(&g_pool_live_allocations);
}

static VOID KdrvLogPoolCount(VOID)
{
    ULONGLONG qpc_stamp=0;
    const LONG64 now_ms=(LONG64)(KeQueryInterruptTimePrecise(&qpc_stamp)/10000ULL);
    LONG64 last=InterlockedCompareExchange64(&g_pool_last_log_ms,0,0);
    if(!last) {
        InterlockedCompareExchange64(&g_pool_last_log_ms,now_ms,0);
        return;
    }
    if(now_ms-last>=30000&&
        InterlockedCompareExchange64(&g_pool_last_log_ms,now_ms,last)==last) {
        const LONG outstanding=InterlockedCompareExchange(
            &g_pool_live_allocations,0,0);
        DbgPrintEx(DPFLTR_IHVDRIVER_ID,DPFLTR_INFO_LEVEL,
            "[DRV:POOL] allocations=%ld\n",outstanding);
    }
}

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
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return GetExceptionCode();
	}
}

static NTSTATUS KdrvFormatDeviceName(PWCHAR buffer, SIZE_T capacity)
{
	static const WCHAR prefix[] = L"\\Device\\Kdrv4_";
	static const WCHAR hex[] = L"0123456789ABCDEF";
	const SIZE_T prefixLength = RTL_NUMBER_OF(prefix) - 1;
	if (!buffer || capacity < prefixLength + 9) return STATUS_BUFFER_TOO_SMALL;
	RtlCopyMemory(buffer, prefix, prefixLength * sizeof(WCHAR));
	for (ULONG i = 0; i < 8; ++i) {
		const ULONG shift = (7 - i) * 4;
		buffer[prefixLength + i] = hex[(KDRV_BUILD_ID >> shift) & 0x0F];
	}
	buffer[prefixLength + 8] = L'\0';
	return STATUS_SUCCESS;
}

/* FNV-1a 32-bit sobre a secção .text do driver */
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
			if (!textSize || textRva > imageSize || textSize > imageSize - textRva)
				goto Exit;
			break;
		}
		if (!textSize) goto Exit;
		status = STATUS_SUCCESS;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		status = GetExceptionCode();
		goto Exit;
	}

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
		hashOut[i * 2] = hex[digest[i] >> 4];
		hashOut[i * 2 + 1] = hex[digest[i] & 0x0f];
	}
	hashOut[64] = '\0';

Exit:
	if (hash) BCryptDestroyHash(hash);
	if (hashObject) KdrvFreePool(hashObject, 'hDKK');
	if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
	if (!NT_SUCCESS(status)) RtlZeroMemory(hashOut, 65);
	return status;
}

#define KDRV_PID_ALLOWLIST_CAP 16
static KSPIN_LOCK g_pid_lock;
static ULONG g_pid_allowlist[KDRV_PID_ALLOWLIST_CAP];
static ULONG g_pid_count = 0;

static BOOLEAN IsPidAllowed(ULONG pid) {
    KIRQL irql;
    KeAcquireSpinLock(&g_pid_lock, &irql);
    BOOLEAN found = FALSE;
    for (ULONG i = 0; i < g_pid_count; i++) {
        if (g_pid_allowlist[i] == pid) { found = TRUE; break; }
    }
    KeReleaseSpinLock(&g_pid_lock, irql);
    return found;
}

static NTSTATUS RegisterPid(ULONG pid) {
	KIRQL irql;
	BOOLEAN duplicate = FALSE;
	NTSTATUS status = STATUS_SUCCESS;
	ULONG count;
	KeAcquireSpinLock(&g_pid_lock, &irql);
	for (ULONG i = 0; i < g_pid_count; i++) {
		if (g_pid_allowlist[i] == pid) { duplicate = TRUE; break; }
	}
	if (!duplicate) {
		if (g_pid_count < KDRV_PID_ALLOWLIST_CAP)
			g_pid_allowlist[g_pid_count++] = pid;
		else
			status = STATUS_INSUFFICIENT_RESOURCES;
	}
	count = g_pid_count;
	KeReleaseSpinLock(&g_pid_lock, irql);
	if (NT_SUCCESS(status))
		DbgPrint("[KDRV] REGISTER_PID pid=%lu result=%s count=%lu cap=%lu\n",
			pid, duplicate ? "duplicate-idempotent" : "registered",
			count, (ULONG)KDRV_PID_ALLOWLIST_CAP);
	else
		DbgPrint("[KDRV] REGISTER_PID rejected pid=%lu status=0x%08X count=%lu cap=%lu\n",
			pid, (ULONG)status, count, (ULONG)KDRV_PID_ALLOWLIST_CAP);
	return status;
}

NTSTATUS DriverDispatch(PDEVICE_OBJECT DeviceObject, PIRP Irp);
VOID DriverUnloadDummy(PDRIVER_OBJECT DriverObject);
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);
static NTSTATUS RealInit(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);
static NTSTATUS KdrvFindMappedBase(PVOID *pBase, PULONG pSize);

static BOOLEAN KdrvAliasTargetsDevice(PCWSTR aliasPath, PDEVICE_OBJECT expected)
{
	UNICODE_STRING alias;
	PFILE_OBJECT fileObject = NULL;
	PDEVICE_OBJECT target = NULL;
	NTSTATUS status;
	RtlInitUnicodeString(&alias, aliasPath);
	status = IoGetDeviceObjectPointer(&alias, FILE_READ_ATTRIBUTES,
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
	DbgPrint("[KDRV] unload alias=%ws owned=yes delete=0x%08X\n", aliasPath, status);
}

static VOID KdrvLogDeviceNameOwner(PUNICODE_STRING deviceName)
{
	PFILE_OBJECT fileObject = NULL;
	PDEVICE_OBJECT target = NULL;
	NTSTATUS status = IoGetDeviceObjectPointer(deviceName, FILE_READ_ATTRIBUTES,
		&fileObject, &target);
	if (!NT_SUCCESS(status)) {
		DbgPrint("[KDRV] collision owner lookup name=%wZ status=0x%08X\n",
			deviceName, status);
		return;
	}
	PDRIVER_OBJECT owner = target->DriverObject;
	DbgPrint("[KDRV] collision owner name=%wZ driver=%wZ image_base=%p image_size=0x%lX\n",
		deviceName, owner ? &owner->DriverName : NULL,
		owner ? owner->DriverStart : NULL, owner ? owner->DriverSize : 0);
	ObDereferenceObject(fileObject);
}

static NTSTATUS RealInit(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
	NTSTATUS status;
	PDEVICE_OBJECT deviceObject = NULL;
	UNICODE_STRING deviceName, symLink, portAlias;
	WCHAR deviceNameBuffer[64] = {};
	PVOID imageBase = g_MappedBase ? g_MappedBase : DriverObject->DriverStart;
	ULONG imageSize = g_MappedBase ? g_MappedSize : 0;
	if (!imageBase) {
		DbgPrint("[KDRV] RealInit: no image base (mapped globals null, DriverStart null) build=%lu\n",
			KDRV_BUILD_ID);
		return STATUS_INVALID_IMAGE_FORMAT;
	}
	if (!imageSize && !NT_SUCCESS(KdrvGetImageSize(imageBase, &imageSize))) {
		DbgPrint("[KDRV] image headers invalid build=%lu base=%p\n",
			KDRV_BUILD_ID, imageBase);
		return STATUS_INVALID_IMAGE_FORMAT;
	}
	g_DriverTextFnv = KdrvFnv1aTextSection(imageBase, imageSize);
	if (!g_DriverTextFnv) {
		DbgPrint("[KDRV] .text fnv failed build=%lu base=%p size=0x%lX\n",
			KDRV_BUILD_ID, imageBase, imageSize);
		return STATUS_INVALID_IMAGE_FORMAT;
	}
	status = KdrvFormatDeviceName(deviceNameBuffer,
		RTL_NUMBER_OF(deviceNameBuffer));
	if (!NT_SUCCESS(status)) return status;
	RtlInitUnicodeString(&deviceName, deviceNameBuffer);

	status = IoCreateDevice(
		DriverObject,
		0,
		&deviceName,
		FILE_DEVICE_UNKNOWN,
		0,
		FALSE,
		&deviceObject
	);

	if (status == STATUS_OBJECT_NAME_COLLISION) {
		DbgPrint("[KDRV] dual_load_guard build=%lu device=%wZ status=already_loaded; returning STATUS_DEVICE_BUSY\n",
			KDRV_BUILD_ID, &deviceName);
		KdrvLogDeviceNameOwner(&deviceName);
		return STATUS_DEVICE_BUSY;
	}
	if (!NT_SUCCESS(status)) {
		DbgPrint("[KDRV] FATAL IoCreateDevice build=%lu name=%wZ status=0x%08X\n",
			KDRV_BUILD_ID, &deviceName, status);
		return status;
	}
	DbgPrint("[KDRV] IoCreateDevice OK build=%lu name=%wZ base=%p image=0x%lX fnv=0x%08X\n",
		KDRV_BUILD_ID, &deviceName, imageBase, imageSize, g_DriverTextFnv);

	DriverObject->MajorFunction[IRP_MJ_CREATE] = DriverDispatch;
	DriverObject->MajorFunction[IRP_MJ_CLOSE] = DriverDispatch;
	DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DriverDispatch;
	DriverObject->DriverUnload = DriverUnloadDummy;
	DriverObject->Flags |= DO_BUFFERED_IO;
	g_DriverObject = DriverObject;
	g_KdrvDeviceObject = deviceObject;
	g_DriverBase = imageBase;
	g_DriverSize = imageSize;
	KeInitializeSpinLock(&g_pid_lock);

	/* Defect: the fixed alias could keep opening a stale, already mapped image. */
	RtlInitUnicodeString(&symLink, L"\\??\\Kdrv4");
	RtlInitUnicodeString(&portAlias, L"\\??\\NtPort");
	IoDeleteSymbolicLink(&symLink);
	IoDeleteSymbolicLink(&portAlias);
	status = IoCreateSymbolicLink(&symLink, &deviceName);
	if (!NT_SUCCESS(status)) {
		DbgPrint("[KDRV] FATAL alias takeover name=%wZ target=%wZ status=0x%08X\n",
			&symLink, &deviceName, status);
		IoDeleteDevice(deviceObject);
		g_KdrvDeviceObject = NULL;
		return status;
	}
	status = IoCreateSymbolicLink(&portAlias, &deviceName);
	if (!NT_SUCCESS(status)) {
		DbgPrint("[KDRV] FATAL alias takeover name=%wZ target=%wZ status=0x%08X\n",
			&portAlias, &deviceName, status);
		KdrvDeleteAliasIfOwned(L"\\??\\Kdrv4", deviceObject);
		IoDeleteDevice(deviceObject);
		g_KdrvDeviceObject = NULL;
		return status;
	}
	deviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
	DbgPrint("[KDRV] aliases claimed build=%lu device=%wZ Kdrv4=yes NtPort=yes\n",
		KDRV_BUILD_ID, &deviceName);
	return STATUS_SUCCESS;
}

/* Scan backwards from DriverEntry one page at a time to find the mapped PE header.
   MmIsAddressValid guards every dereference so unmapped nonpaged VAs are skipped
   rather than faulting into an unregistered exception frame (bugcheck 0x50). */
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
			if (nt->Signature != IMAGE_NT_SIGNATURE) continue;
			if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) continue;
			ULONG imageSize = nt->OptionalHeader.SizeOfImage;
			if (imageSize < 0x1000 || imageSize > 0x40000000) continue;
			ULONG_PTR entryRva = (ULONG_PTR)DriverEntry - addr;
			if (entryRva >= imageSize) continue;
			*pBase = (PVOID)addr;
			*pSize = imageSize;
			return STATUS_SUCCESS;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {}
	}
	DbgPrint("[KDRV] KdrvFindMappedBase: scan exhausted after %lu iterations build=%lu\n", i, KDRV_BUILD_ID);
	return STATUS_INVALID_IMAGE_FORMAT;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
	/* --- FIX A: PassAllocationPtr — arg1 is page-aligned and starts with MZ --- */
	if (DriverObject != NULL &&
		((ULONG_PTR)DriverObject & 0xFFF) == 0 &&
		MmIsAddressValid(DriverObject) &&
		((PIMAGE_DOS_HEADER)DriverObject)->e_magic == IMAGE_DOS_SIGNATURE)
	{
		PVOID base = (PVOID)DriverObject;
		PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)base;
		if (dos->e_lfanew < (LONG)sizeof(IMAGE_DOS_HEADER) || dos->e_lfanew > 0x400) {
			DbgPrint("[KDRV] PassAllocationPtr: bad e_lfanew=0x%X build=%lu\n", dos->e_lfanew, KDRV_BUILD_ID);
			return STATUS_INVALID_IMAGE_FORMAT;
		}
		PVOID ntAddr = (PVOID)((PUCHAR)base + dos->e_lfanew);
		if (!MmIsAddressValid(ntAddr)) {
			DbgPrint("[KDRV] PassAllocationPtr: NT headers page not valid build=%lu\n", KDRV_BUILD_ID);
			return STATUS_INVALID_IMAGE_FORMAT;
		}
		PIMAGE_NT_HEADERS64 nt = (PIMAGE_NT_HEADERS64)ntAddr;
		if (nt->Signature != IMAGE_NT_SIGNATURE ||
			nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
			DbgPrint("[KDRV] PassAllocationPtr: bad NT signature build=%lu\n", KDRV_BUILD_ID);
			return STATUS_INVALID_IMAGE_FORMAT;
		}
		ULONG imageSize = nt->OptionalHeader.SizeOfImage;
		if (imageSize < 0x1000 || imageSize > 0x40000000) {
			DbgPrint("[KDRV] PassAllocationPtr: bad SizeOfImage=0x%lX build=%lu\n", imageSize, KDRV_BUILD_ID);
			return STATUS_INVALID_IMAGE_FORMAT;
		}
		g_MappedBase = base;
		g_MappedSize = imageSize;
		DbgPrint("[KDRV] DriverEntry PassAllocationPtr: base=%p size=0x%lX build=%lu\n",
			base, imageSize, KDRV_BUILD_ID);
		UNICODE_STRING driverName;
		RtlInitUnicodeString(&driverName, L"\\Driver\\Kdrv4");
		return IoCreateDriver(&driverName, RealInit);
	}

	/* --- FIX B: NULL arg — default kdmapper path, scan with MmIsAddressValid guards --- */
	if (DriverObject == NULL || RegistryPath == NULL) {
		NTSTATUS st = KdrvFindMappedBase(&g_MappedBase, &g_MappedSize);
		if (!NT_SUCCESS(st)) {
			DbgPrint("[KDRV] DriverEntry: PE base scan failed build=%lu\n", KDRV_BUILD_ID);
			return st;
		}
		DbgPrint("[KDRV] DriverEntry mapped scan: base=%p size=0x%lX build=%lu\n",
			g_MappedBase, g_MappedSize, KDRV_BUILD_ID);
		UNICODE_STRING driverName;
		RtlInitUnicodeString(&driverName, L"\\Driver\\Kdrv4");
		return IoCreateDriver(&driverName, RealInit);
	}

	/* --- Normal service-loaded path --- */
	return RealInit(DriverObject, RegistryPath);
}

static NTSTATUS HandleIoctl(PIO_STACK_LOCATION stack, PIRP Irp, ULONG_PTR* information)
{
	NTSTATUS status = STATUS_SUCCESS;
	PVOID inputBuffer = Irp->AssociatedIrp.SystemBuffer;
	ULONG inputSize = stack->Parameters.DeviceIoControl.InputBufferLength;
	ULONG outputSize = stack->Parameters.DeviceIoControl.OutputBufferLength;
	ULONG ioctl = stack->Parameters.DeviceIoControl.IoControlCode;

	//DbgPrint("[KDRV] HandleIoctl: ioctl=0x%X inLen=%lu outLen=%lu sizeof(KDRV_CMD)=%lu\n", ioctl, inputSize, outputSize, sizeof(KDRV_CMD));

	if (inputBuffer == NULL) return STATUS_INVALID_PARAMETER;
	if (ioctl == IOCTL_KDRV_GET_VERSION) {
		if (inputSize < sizeof(KDRV_VERSION_INFO) ||
			outputSize < sizeof(KDRV_VERSION_INFO)) return STATUS_BUFFER_TOO_SMALL;
		KDRV_VERSION_INFO *version = (KDRV_VERSION_INFO *)inputBuffer;
		RtlZeroMemory(version, sizeof(*version));
		version->struct_size = sizeof(*version);
		version->build_id = KDRV_BUILD_ID;
		{
			static const CHAR hex[] = "0123456789abcdef";
			for (int _i = 0; _i < 8; _i++)
				version->text_hash[_i] = hex[(g_DriverTextFnv >> ((7 - _i) * 4)) & 0xF];
			/* text_hash[8..64] already zeroed */
		}
		*information = sizeof(*version);
		DbgPrint("[KDRV] GET_VERSION build=%lu fnv=0x%08X hash=%s\n",
			version->build_id, g_DriverTextFnv, version->text_hash);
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

	if (inputSize < sizeof(KDRV_CMD) || outputSize < sizeof(KDRV_CMD))
		return STATUS_BUFFER_TOO_SMALL;

	KDRV_CMD* cmd = (KDRV_CMD*)inputBuffer;
	*information = sizeof(KDRV_CMD);

	switch (ioctl) {
	case IOCTL_KDRV_PING: {
		cmd->base = (ULONGLONG)g_DriverBase;
		cmd->image_size = g_DriverSize;
		cmd->status = STATUS_SUCCESS;
		break;
	}

	case IOCTL_KDRV_READ: {
		DbgPrint("[KDRV] READ: pid=%lu src=0x%llx size=%llu\n", cmd->pid, cmd->src, cmd->size);
		if (cmd->pid == 0) {
			DbgPrint("[KDRV] READ FAIL: pid=0 (line 137)\n");
			cmd->status = STATUS_INVALID_PARAMETER;
			break;
		}
		if (!IsPidAllowed(cmd->pid)) {
			DbgPrint("[KDRV] READ FAIL: pid=%lu not in allowlist\n", cmd->pid);
			cmd->status = STATUS_ACCESS_DENIED;
			break;
		}
		if (cmd->size == 0 || cmd->size > sizeof(cmd->reserved)) {
			DbgPrint("[KDRV] READ FAIL: size=%llu invalid (line 141)\n", cmd->size);
			cmd->status = STATUS_INVALID_BUFFER_SIZE;
			break;
		}
		if (cmd->src == 0 || cmd->src >= 0x7FFFFFFF0000ULL) {
			DbgPrint("[KDRV] READ FAIL: src=0x%llx invalid (line 144)\n", cmd->src);
			cmd->status = STATUS_INVALID_ADDRESS;
			break;
		}
		// removed ProbeForWrite - copy to cmd->reserved[] instead (kernel memory, no probe needed)

		PEPROCESS targetProcess = NULL;
		status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)cmd->pid, &targetProcess);
		DbgPrint("[KDRV] PsLookupProcessByProcessId returned 0x%X\n", status);
		if (!NT_SUCCESS(status)) {
			DbgPrint("[KDRV] READ FAIL: PsLookupProcessByProcessId failed\n");
			cmd->status = STATUS_NOT_FOUND;
			break;
		}

		PVOID kernelBuffer = KdrvAllocatePool((SIZE_T)cmd->size, 'vrDK');
		if (kernelBuffer == NULL) {
			ObDereferenceObject(targetProcess);
			cmd->status = STATUS_INSUFFICIENT_RESOURCES;
			break;
		}

		{
			KAPC_STATE apc;
			MM_COPY_ADDRESS sa = { 0 };
			SIZE_T got = 0;
			sa.VirtualAddress = (PVOID)cmd->src;

			KeStackAttachProcess(targetProcess, &apc);
			DbgPrint("[KDRV] KeStackAttachProcess OK, calling MmCopyMemory src=0x%llx size=%llu\n", cmd->src, cmd->size);
			status = MmCopyMemory(kernelBuffer, sa, (SIZE_T)cmd->size, MM_COPY_MEMORY_VIRTUAL, &got);
			DbgPrint("[KDRV] MmCopyMemory returned 0x%X, got=%zu bytes\n", status, got);
			KeUnstackDetachProcess(&apc);
			DbgPrint("[KDRV] KeUnstackDetachProcess OK\n");

			if (got > 0) {
				__try {
					RtlCopyMemory(cmd->reserved, kernelBuffer, got);
					DbgPrint("[KDRV] RtlCopyMemory to cmd->reserved OK\n");
				}
				__except (EXCEPTION_EXECUTE_HANDLER) {
					status = STATUS_ACCESS_VIOLATION;
					DbgPrint("[KDRV] RtlCopyMemory exception\n");
				}

				if (NT_SUCCESS(status) && got != (SIZE_T)cmd->size) {
					status = STATUS_PARTIAL_COPY;
					DbgPrint("[KDRV] Partial copy: got=%zu, expected=%llu\n", got, cmd->size);
				}
			}
		}

		KdrvFreePool(kernelBuffer, 'vrDK');
		ObDereferenceObject(targetProcess);
		cmd->status = status;
		break;
	}

	case IOCTL_KDRV_REGISTER_PID: {
		if (cmd->pid == 0) {
			cmd->status = STATUS_INVALID_PARAMETER;
			break;
		}
		status = RegisterPid(cmd->pid);
		cmd->status = status;
		break;
	}

	case IOCTL_KDRV_BASE: {
		//DbgPrint("[KDRV] GET_BASE: op=%u pid=%lu src=0x%llx\n", cmd->op, cmd->pid, cmd->src);
		if (cmd->pid == 0) {
			//DbgPrint("[KDRV] GET_BASE failed: pid=0\n");
			cmd->status = STATUS_INVALID_PARAMETER;
			break;
		}

		PEPROCESS targetProcess = NULL;
		status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)cmd->pid, &targetProcess);
		if (!NT_SUCCESS(status)) {
			cmd->status = STATUS_NOT_FOUND;
			break;
		}

		cmd->base = (ULONGLONG)(ULONG_PTR)PsGetProcessSectionBaseAddress(targetProcess);
		ObDereferenceObject(targetProcess);
		cmd->status = (cmd->base == 0) ? STATUS_INVALID_ADDRESS : STATUS_SUCCESS;
		break;
	}

	case IOCTL_KDRV_MODULES: {

		if (cmd->pid == 0) {
			cmd->status = STATUS_INVALID_PARAMETER;
			break;
		}

		PEPROCESS targetProcess = NULL;
		status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)cmd->pid, &targetProcess);
		if (!NT_SUCCESS(status)) {
			cmd->status = STATUS_NOT_FOUND;
			break;
		}

		MOD_ENTRY* out = (MOD_ENTRY*)cmd->reserved;
		ULONG max_entries = (sizeof(KDRV_CMD) - offsetof(KDRV_CMD, reserved)) / sizeof(MOD_ENTRY);
		ULONG n = 0;
		ULONG walked = 0;
		status = STATUS_SUCCESS;

		{
			KAPC_STATE apc;
			KeStackAttachProcess(targetProcess, &apc);

			PVOID peb_address = PsGetProcessPeb(targetProcess);
			K_PEB peb = { 0 };
			if (!peb_address) {
				status = STATUS_NOT_FOUND;
			} else {
				status = KdrvCopyAttachedUserMemory(
					peb_address, &peb, sizeof(peb));
			}

			if (NT_SUCCESS(status) && peb.Ldr) {
				K_PEB_LDR_DATA ldr = { 0 };
				status = KdrvCopyAttachedUserMemory(
					peb.Ldr, &ldr, sizeof(ldr));

				if (NT_SUCCESS(status)) {
					const ULONG_PTR head =
						(ULONG_PTR)peb.Ldr +
						FIELD_OFFSET(K_PEB_LDR_DATA, InMemoryOrderModuleList);
					ULONG_PTR current =
						(ULONG_PTR)ldr.InMemoryOrderModuleList.Flink;

					while (current != head &&
						n < max_entries && walked < max_entries) {
						++walked;
						const ULONG link_offset =
							FIELD_OFFSET(K_LDR_DATA_TABLE_ENTRY,
								InMemoryOrderLinks);
						if (current < 0x10000 + link_offset ||
							current > 0x00007FFFFFFFFFFFULL) {
							status = STATUS_INVALID_ADDRESS;
							break;
						}

						K_LDR_DATA_TABLE_ENTRY entry = { 0 };
						PVOID entry_address =
							(PVOID)(current - link_offset);
						status = KdrvCopyAttachedUserMemory(
							entry_address, &entry, sizeof(entry));
						if (!NT_SUCCESS(status)) break;

						const ULONG_PTR next =
							(ULONG_PTR)entry.InMemoryOrderLinks.Flink;
						const ULONG name_bytes = entry.BaseDllName.Length;
						if (entry.DllBase &&
							(ULONG_PTR)entry.DllBase >= 0x10000 &&
							(ULONG_PTR)entry.DllBase <= 0x00007FFFFFFFFFFFULL &&
							entry.SizeOfImage != 0 &&
							entry.BaseDllName.Buffer &&
							name_bytes != 0 &&
							name_bytes <= 0x200 &&
							(name_bytes % sizeof(WCHAR)) == 0) {
							WCHAR name[64] = { 0 };
							const ULONG copy_bytes =
								name_bytes < sizeof(name) - sizeof(WCHAR)
									? name_bytes
									: (ULONG)(sizeof(name) - sizeof(WCHAR));
							status = KdrvCopyAttachedUserMemory(
								entry.BaseDllName.Buffer, name, copy_bytes);
							if (!NT_SUCCESS(status)) break;

							out[n].base = (ULONGLONG)(ULONG_PTR)entry.DllBase;
							out[n].size = entry.SizeOfImage;
							RtlZeroMemory(out[n].name, sizeof(out[n].name));
							const ULONG chars = copy_bytes / sizeof(WCHAR);
							for (ULONG i = 0; i < chars; ++i)
								out[n].name[i] = (CHAR)(name[i] & 0xFF);
							++n;
						}

						if (next == 0) {
							status = STATUS_INVALID_ADDRESS;
							break;
						}
						current = next;
					}
				}
			} else if (NT_SUCCESS(status)) {
				status = STATUS_NOT_FOUND;
			}

			KeUnstackDetachProcess(&apc);
		}

		ObDereferenceObject(targetProcess);
		cmd->status = status;
		cmd->status2 = n;
		break;
	}

	case IOCTL_KDRV_HASH_MODULE_TEXT: {
		if (cmd->pid == 0 || cmd->src == 0 || cmd->size == 0 || cmd->size > 0x20000000) {
			cmd->status = STATUS_INVALID_PARAMETER;
			break;
		}
		PEPROCESS targetProcess = NULL;
		status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)cmd->pid, &targetProcess);
		if (!NT_SUCCESS(status)) {
			cmd->status = STATUS_NOT_FOUND;
			break;
		}
		ULONG imageSize = (ULONG)cmd->size;
		PVOID kernelBuffer = KdrvAllocatePool(imageSize, 'txDK');
		if (!kernelBuffer) {
			ObDereferenceObject(targetProcess);
			cmd->status = STATUS_INSUFFICIENT_RESOURCES;
			break;
		}
		{
			KAPC_STATE apc;
			KeStackAttachProcess(targetProcess, &apc);
			status = KdrvCopyAttachedUserMemory(
				(PVOID)(ULONG_PTR)cmd->src, kernelBuffer, imageSize);
			KeUnstackDetachProcess(&apc);
		}
		if (NT_SUCCESS(status)) {
			CHAR hashBuf[65] = {};
			status = KdrvHashImageText(kernelBuffer, imageSize, hashBuf);
			if (NT_SUCCESS(status))
				RtlCopyMemory(cmd->reserved, hashBuf, 65);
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
		status = STATUS_SUCCESS;
		information = 0;
		break;

	case IRP_MJ_DEVICE_CONTROL:
		status = HandleIoctl(stack, Irp, &information);
		break;

	default:
		status = STATUS_INVALID_DEVICE_REQUEST;
		information = 0;
		break;
	}

	Irp->IoStatus.Status = status;
	Irp->IoStatus.Information = information;
	IoCompleteRequest(Irp, IO_NO_INCREMENT);

	return status;
}

VOID DriverUnloadDummy(PDRIVER_OBJECT DriverObject)
{
	PDEVICE_OBJECT device = g_KdrvDeviceObject;
	if (!device && DriverObject) device = DriverObject->DeviceObject;
	/* Defect: an older mapped build must not remove aliases already taken by a newer build. */
	KdrvDeleteAliasIfOwned(L"\\??\\Kdrv4", device);
	KdrvDeleteAliasIfOwned(L"\\??\\NtPort", device);
	if (device) IoDeleteDevice(device);
	if (DriverObject == g_DriverObject) {
		g_KdrvDeviceObject = NULL;
		g_DriverObject = NULL;
		g_DriverBase = NULL;
		g_DriverSize = 0;
		RtlZeroMemory(g_DriverTextSha256, sizeof(g_DriverTextSha256));
	}
}
