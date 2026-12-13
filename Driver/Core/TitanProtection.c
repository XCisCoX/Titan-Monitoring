#include <ntifs.h>
#include "TitanInternal.h"

/*
 * Per-process PPL removal, derived from Mattiwatti/PPLKiller (src/main.cpp).
 *
 * The PPL flag lives in the opaque EPROCESS structure.  There is no user-mode
 * API that clears it, so the bit-clearing half of this feature stays in the
 * kernel.  The user-mode side in Dashboard/ProcessActions.cpp only asks this
 * device to clear the target's protection, then terminates the now-normal
 * process handle.
 */

#define TITAN_PS_SEARCH_START 0x600u
#define TITAN_PROTECTION_TAG 'tPTT'

#ifndef PROCESS_QUERY_LIMITED_INFORMATION
#define PROCESS_QUERY_LIMITED_INFORMATION 0x1000u
#endif
#ifndef PROCESS_TERMINATE
#define PROCESS_TERMINATE 0x0001u
#endif

typedef enum _TITAN_PS_PROTECTED_TYPE {
    TitanPsProtectedTypeNone,
    TitanPsProtectedTypeProtectedLight,
    TitanPsProtectedTypeProtected,
    TitanPsProtectedTypeMax
} TITAN_PS_PROTECTED_TYPE;

typedef union _TITAN_PS_PROTECTION {
    struct {
        UCHAR Type : 3;
        UCHAR Audit : 1;
        UCHAR Signer : 4;
    } s;
    UCHAR Level;
} TITAN_PS_PROTECTION;

typedef struct _TITAN_SYSTEM_PROCESS_INFORMATION {
    ULONG NextEntryOffset;
    ULONG NumberOfThreads;
    LARGE_INTEGER SpareLi1;
    LARGE_INTEGER SpareLi2;
    LARGE_INTEGER SpareLi3;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UNICODE_STRING ImageName;
    KPRIORITY BasePriority;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
    ULONG HandleCount;
    ULONG SessionId;
    ULONG_PTR PageDirectoryBase;
    SIZE_T PeakVirtualSize;
    SIZE_T VirtualSize;
    ULONG PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivatePageCount;
    LARGE_INTEGER ReadOperationCount;
    LARGE_INTEGER WriteOperationCount;
    LARGE_INTEGER OtherOperationCount;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
} TITAN_SYSTEM_PROCESS_INFORMATION, *PTITAN_SYSTEM_PROCESS_INFORMATION;

NTSYSCALLAPI
NTSTATUS
NTAPI
ZwQuerySystemInformation(
    _In_ ULONG SystemInformationClass,
    _Out_opt_ PVOID SystemInformation,
    _In_ ULONG SystemInformationLength,
    _Out_opt_ PULONG ReturnLength
    );

NTSYSCALLAPI
NTSTATUS
NTAPI
ZwQueryInformationProcess(
    _In_ HANDLE ProcessHandle,
    _In_ PROCESSINFOCLASS ProcessInformationClass,
    _Out_ PVOID ProcessInformation,
    _In_ ULONG ProcessInformationLength,
    _Out_opt_ PULONG ReturnLength
    );

static PDEVICE_OBJECT TitanProtectionDevice;
static PDEVICE_OBJECT TitanQueryDevice;
static FAST_MUTEX TitanProtectionLock;
static ULONG TitanProtectionOffset;
static BOOLEAN TitanProtectionOffsetKnown;

DECLARE_CONST_UNICODE_STRING(TitanProtectionName, L"\\Device\\TitanControl");
DECLARE_CONST_UNICODE_STRING(TitanProtectionLinkName, L"\\DosDevices\\Global\\TitanControl");
DECLARE_CONST_UNICODE_STRING(TitanControlSddl,
    L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
DECLARE_CONST_UNICODE_STRING(TitanQueryName, L"\\Device\\TitanQuery");
DECLARE_CONST_UNICODE_STRING(TitanQueryLinkName, L"\\DosDevices\\Global\\TitanQuery");
DECLARE_CONST_UNICODE_STRING(TitanQuerySddl,
    L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;WD)");

static const GUID TitanProtectionSecurityClass = {
    0x9e5c6f2a, 0x4d31, 0x4e0b, {0x88, 0x27, 0x13, 0x54, 0x0c, 0x99, 0x71, 0x42}
};
static const GUID TitanQuerySecurityClass = {
    0x2c1d7e64, 0x7a93, 0x4f8d, {0x9b, 0x18, 0x5e, 0x73, 0x6f, 0x22, 0x41, 0x8d}
};

static NTSTATUS TitanFindProtectionOffset(_Out_ PULONG ProtectionOffset)
{
    *ProtectionOffset = 0;

    PULONG candidates = ExAllocatePoolZero(NonPagedPoolNx, PAGE_SIZE * sizeof(ULONG),
                                           TITAN_PROTECTION_TAG);
    if (candidates == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    ULONG size = 0;
    NTSTATUS status = ZwQuerySystemInformation(5 /* SystemProcessInformation */, NULL, 0, &size);
    if (status != STATUS_INFO_LENGTH_MISMATCH || size == 0) {
        ExFreePoolWithTag(candidates, TITAN_PROTECTION_TAG);
        return status == STATUS_SUCCESS ? STATUS_INVALID_BUFFER_SIZE : status;
    }

    PTITAN_SYSTEM_PROCESS_INFORMATION processes = ExAllocatePoolZero(
        NonPagedPoolNx, (SIZE_T)size * 2u, TITAN_PROTECTION_TAG);
    if (processes == NULL) {
        ExFreePoolWithTag(candidates, TITAN_PROTECTION_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    status = ZwQuerySystemInformation(5, processes, size * 2u, NULL);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(processes, TITAN_PROTECTION_TAG);
        ExFreePoolWithTag(candidates, TITAN_PROTECTION_TAG);
        return status;
    }

    ULONG protectedCount = 0;
    PTITAN_SYSTEM_PROCESS_INFORMATION entry = processes;
    for (;;) {
        OBJECT_ATTRIBUTES attributes;
        CLIENT_ID clientId;
        HANDLE processHandle = NULL;

        InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        clientId.UniqueProcess = entry->UniqueProcessId;
        clientId.UniqueThread = NULL;
        status = ZwOpenProcess(&processHandle, PROCESS_QUERY_LIMITED_INFORMATION,
                               &attributes, &clientId);
        if (NT_SUCCESS(status)) {
            TITAN_PS_PROTECTION protection;
            status = ZwQueryInformationProcess(processHandle, ProcessProtectionInformation,
                                               &protection, sizeof(protection), NULL);
            if (NT_SUCCESS(status) && protection.Level != 0) {
                PEPROCESS process = NULL;
                status = ObReferenceObjectByHandle(processHandle, PROCESS_QUERY_LIMITED_INFORMATION,
                                                   *PsProcessType, KernelMode, (PVOID *)&process, NULL);
                if (NT_SUCCESS(status)) {
                    const ULONG_PTR end = (ULONG_PTR)ALIGN_UP_BY(process, PAGE_SIZE) -
                                          (ULONG_PTR)process;
                    for (ULONG_PTR offset = TITAN_PS_SEARCH_START; offset < end; ++offset) {
                        const UCHAR candidate = *((PUCHAR)process + offset);
                        if (candidate == protection.Level) {
                            ++candidates[offset];
                        }
                    }
                    ++protectedCount;
                    ObDereferenceObject(process);
                }
            }
            ZwClose(processHandle);
        }

        if (entry->NextEntryOffset == 0) {
            break;
        }
        entry = (PTITAN_SYSTEM_PROCESS_INFORMATION)((PUCHAR)entry + entry->NextEntryOffset);
    }

    ExFreePoolWithTag(processes, TITAN_PROTECTION_TAG);

    if (protectedCount == 0) {
        ExFreePoolWithTag(candidates, TITAN_PROTECTION_TAG);
        return STATUS_NO_MORE_ENTRIES;
    }

    ULONG bestOffset = 0;
    ULONG bestCount = 0;
    for (ULONG offset = TITAN_PS_SEARCH_START; offset < PAGE_SIZE; ++offset) {
        if (candidates[offset] > bestCount) {
            bestOffset = offset;
            bestCount = candidates[offset];
        }
    }
    if (bestCount == 0 || bestCount != protectedCount) {
        ExFreePoolWithTag(candidates, TITAN_PROTECTION_TAG);
        return STATUS_NOT_FOUND;
    }

    ULONG matches = 0;
    for (ULONG offset = TITAN_PS_SEARCH_START; offset < PAGE_SIZE; ++offset) {
        if (candidates[offset] == bestCount) {
            ++matches;
        }
    }
    ExFreePoolWithTag(candidates, TITAN_PROTECTION_TAG);
    if (matches != 1) {
        return STATUS_NOT_FOUND;
    }

    *ProtectionOffset = bestOffset;
    return STATUS_SUCCESS;
}

NTSTATUS TitanUnprotectProcess(_In_ ULONG ProcessId)
{
    if (ProcessId <= 4u || ProcessId == HandleToULong(PsGetCurrentProcessId())) {
        return STATUS_INVALID_PARAMETER;
    }

    ExAcquireFastMutex(&TitanProtectionLock);
    if (!TitanProtectionOffsetKnown) {
        ULONG offset = 0;
        const NTSTATUS status = TitanFindProtectionOffset(&offset);
        if (!NT_SUCCESS(status)) {
            ExReleaseFastMutex(&TitanProtectionLock);
            return status;
        }
        TitanProtectionOffset = offset;
        TitanProtectionOffsetKnown = TRUE;
    }
    const ULONG protectionOffset = TitanProtectionOffset;
    ExReleaseFastMutex(&TitanProtectionLock);

    PEPROCESS process = NULL;
    NTSTATUS status = PsLookupProcessByProcessId(ULongToHandle(ProcessId), &process);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    TITAN_PS_PROTECTION *protection =
        (TITAN_PS_PROTECTION *)((PUCHAR)process + protectionOffset);
    if (protection->Level == 0) {
        status = STATUS_SUCCESS;
    } else if (protection->s.Type != TitanPsProtectedTypeProtectedLight) {
        status = STATUS_ACCESS_DENIED;
    } else {
        /*
         * Goodnight sweet prince: clear Type/Audit/Signer in one byte.
         * PatchGuard on Windows 10 18362+ may bugcheck later because this is a
         * protected-process modification; PPLKiller has the same constraint.
         */
        protection->Level = 0;
        status = STATUS_SUCCESS;
    }

    ObDereferenceObject(process);
    return status;
}

NTSTATUS TitanTerminateProcess(_In_ ULONG ProcessId)
{
    NTSTATUS status = TitanUnprotectProcess(ProcessId);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    OBJECT_ATTRIBUTES attributes;
    CLIENT_ID clientId;
    HANDLE processHandle = NULL;

    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    clientId.UniqueProcess = ULongToHandle(ProcessId);
    clientId.UniqueThread = NULL;
    status = ZwOpenProcess(&processHandle, PROCESS_TERMINATE, &attributes, &clientId);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = ZwTerminateProcess(processHandle, STATUS_PROCESS_IS_TERMINATING);
    ZwClose(processHandle);
    return status;
}

static NTSTATUS TitanProtectionControl(PIRP Irp, PIO_STACK_LOCATION Stack, ULONG_PTR *Written)
{
    const ULONG code = Stack->Parameters.DeviceIoControl.IoControlCode;
    const ULONG input = Stack->Parameters.DeviceIoControl.InputBufferLength;
    const ULONG output = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buffer = Irp->AssociatedIrp.SystemBuffer;

    if (code == TITAN_IOCTL_PROCESS_SNAPSHOT || code == TITAN_IOCTL_THREAD_SNAPSHOT ||
        code == TITAN_IOCTL_PROCESS_ACTION || code == TITAN_IOCTL_NETWORK_SNAPSHOT) {
        return TitanProcessControl(Irp, Stack, Written, FALSE);
    }
    if (code != TITAN_IOCTL_UNPROTECT_PROCESS && code != TITAN_IOCTL_TERMINATE_PROCESS) {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    if (input != sizeof(TITAN_DRIVER_REQUEST) || output != 0 || buffer == NULL) {
        return STATUS_INFO_LENGTH_MISMATCH;
    }

    TITAN_DRIVER_REQUEST request;
    RtlCopyMemory(&request, buffer, sizeof(request));
    if (request.version != TITAN_DRIVER_VERSION || request.size != sizeof(request) ||
        request.reserved != 0 || request.arg == 0) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    *Written = 0;
    if (code == TITAN_IOCTL_TERMINATE_PROCESS) {
        return TitanTerminateProcess(request.arg);
    }
    return TitanUnprotectProcess(request.arg);
}

NTSTATUS TitanProtectionDispatch(_In_ PIRP Irp, _In_ PIO_STACK_LOCATION Stack,
                                 _Out_ ULONG_PTR *Written)
{
    *Written = 0;
    switch (Stack->MajorFunction) {
    case IRP_MJ_CREATE:
        if (ReadAcquire(&Titan.Closing) != 0) {
            return STATUS_DELETE_PENDING;
        }
        if (Stack->FileObject->FileName.Length != 0 || Stack->FileObject->RelatedFileObject != NULL) {
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        *Written = FILE_OPENED;
        return STATUS_SUCCESS;
    case IRP_MJ_CLEANUP:
    case IRP_MJ_CLOSE:
        return STATUS_SUCCESS;
    case IRP_MJ_DEVICE_CONTROL:
        return TitanProtectionControl(Irp, Stack, Written);
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

BOOLEAN TitanIsProtectionDevice(_In_ PDEVICE_OBJECT Device)
{
    return TitanProtectionDevice != NULL && Device == TitanProtectionDevice;
}

NTSTATUS TitanProtectionInitialize(_In_ PDRIVER_OBJECT Driver)
{
    ExInitializeFastMutex(&TitanProtectionLock);
    TitanProtectionOffsetKnown = FALSE;

    NTSTATUS status = IoCreateDeviceSecure(
        Driver, 0, (PUNICODE_STRING)&TitanProtectionName, TITAN_DRIVER_DEVICE_TYPE,
        FILE_DEVICE_SECURE_OPEN, TRUE, &TitanControlSddl,
        &TitanProtectionSecurityClass, &TitanProtectionDevice);
    if (!NT_SUCCESS(status)) {
        TitanProtectionDevice = NULL;
        return status;
    }

    status = IoCreateSymbolicLink((PUNICODE_STRING)&TitanProtectionLinkName,
                                  (PUNICODE_STRING)&TitanProtectionName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(TitanProtectionDevice);
        TitanProtectionDevice = NULL;
        return status;
    }

    TitanProtectionDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

VOID TitanProtectionDelete(VOID)
{
    if (TitanProtectionDevice == NULL) {
        return;
    }
    IoDeleteSymbolicLink((PUNICODE_STRING)&TitanProtectionLinkName);
    IoDeleteDevice(TitanProtectionDevice);
    TitanProtectionDevice = NULL;
}

BOOLEAN TitanIsQueryDevice(_In_ PDEVICE_OBJECT Device)
{
    return TitanQueryDevice != NULL && Device == TitanQueryDevice;
}

NTSTATUS TitanQueryDispatch(_In_ PIRP Irp, _In_ PIO_STACK_LOCATION Stack,
                            _Out_ ULONG_PTR *Written)
{
    *Written = 0;
    switch (Stack->MajorFunction) {
    case IRP_MJ_CREATE:
        if (ReadAcquire(&Titan.Closing) != 0) {
            return STATUS_DELETE_PENDING;
        }
        if (Stack->FileObject->FileName.Length != 0 || Stack->FileObject->RelatedFileObject != NULL) {
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        *Written = FILE_OPENED;
        return STATUS_SUCCESS;
    case IRP_MJ_CLEANUP:
    case IRP_MJ_CLOSE:
        return STATUS_SUCCESS;
    case IRP_MJ_DEVICE_CONTROL:
        return TitanProcessControl(Irp, Stack, Written, TRUE);
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

NTSTATUS TitanQueryInitialize(_In_ PDRIVER_OBJECT Driver)
{
    NTSTATUS status = IoCreateDeviceSecure(
        Driver, 0, (PUNICODE_STRING)&TitanQueryName, TITAN_DRIVER_DEVICE_TYPE,
        FILE_DEVICE_SECURE_OPEN, TRUE, &TitanQuerySddl,
        &TitanQuerySecurityClass, &TitanQueryDevice);
    if (!NT_SUCCESS(status)) {
        TitanQueryDevice = NULL;
        return status;
    }

    status = IoCreateSymbolicLink((PUNICODE_STRING)&TitanQueryLinkName,
                                  (PUNICODE_STRING)&TitanQueryName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(TitanQueryDevice);
        TitanQueryDevice = NULL;
        return status;
    }

    TitanQueryDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

VOID TitanQueryDelete(VOID)
{
    if (TitanQueryDevice == NULL) {
        return;
    }
    IoDeleteSymbolicLink((PUNICODE_STRING)&TitanQueryLinkName);
    IoDeleteDevice(TitanQueryDevice);
    TitanQueryDevice = NULL;
}
