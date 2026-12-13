#include "TitanInternal.h"
#include <aux_klib.h>

TITAN_CONTEXT Titan;

DECLARE_CONST_UNICODE_STRING(TitanDeviceName, L"\\Device\\TitanMonitor");
DECLARE_CONST_UNICODE_STRING(TitanLinkName, L"\\DosDevices\\Global\\TitanMonitor");

/* Device-specific security class. */
static const GUID TitanSecurityClass = {
    0x7d36be69, 0x9195, 0x4ab4, {0xa8, 0xbb, 0xe7, 0x78, 0x47, 0x76, 0x55, 0x0d}
};

DRIVER_INITIALIZE DriverEntry;
DRIVER_UNLOAD TitanUnload;
DRIVER_DISPATCH TitanDispatch;
DRIVER_DISPATCH TitanUnsupported;

static NTSTATUS TitanFinish(PIRP Irp, NTSTATUS Status, ULONG_PTR Written)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Written;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS TitanOpen(PFILE_OBJECT File)
{
    if (File->FileName.Length != 0 || File->RelatedFileObject != NULL) {
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (ReadAcquire(&Titan.Closing) != 0) {
        return STATUS_DELETE_PENDING;
    }

    KIRQL irql;
    KeAcquireSpinLock(&Titan.ConnectionLock, &irql);
    NTSTATUS status = STATUS_SHARING_VIOLATION;
    if (Titan.Owner == NULL) {
        Titan.Owner = File;
        status = STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&Titan.ConnectionLock, irql);
    return status;
}

static VOID TitanDisconnect(PFILE_OBJECT File)
{
    KIRQL irql;
    KeAcquireSpinLock(&Titan.ConnectionLock, &irql);
    if (Titan.Owner == File && File != NULL) {
        ULONG next = TitanEpoch(TitanCaptureState()) + 1u;
        if (next == 0) {
            next = 1;
        }
        InterlockedExchange64(&Titan.Capture, (LONG64)((UINT64)next << 32));
        Titan.Owner = NULL;
    }
    KeReleaseSpinLock(&Titan.ConnectionLock, irql);
}

static VOID TitanQuery(TITAN_DRIVER_HEALTH *Health)
{
    RtlZeroMemory(Health, sizeof(*Health));
    Health->version = TITAN_DRIVER_VERSION;
    Health->size = sizeof(*Health);
    Health->known_mask = TITAN_MASK_ALL;
    Health->available_mask = Titan.Available;
    Health->enabled_mask = (ULONG)TitanCaptureState();
    Health->shard_count = Titan.ShardCount;
    Health->capacity = Titan.ShardCount * TITAN_SLOT_COUNT;
    Health->queued = TitanQueued();
    Health->qpc_frequency = (UINT64)Titan.QpcFrequency.QuadPart;
    Health->qpc_now = (UINT64)KeQueryPerformanceCounter(NULL).QuadPart;
    Health->attempts = (UINT64)ReadAcquire64(&Titan.Attempts);
    Health->enqueued = (UINT64)ReadAcquire64(&Titan.Enqueued);
    Health->dropped_full = (UINT64)ReadAcquire64(&Titan.DroppedFull);
    Health->dropped_busy = (UINT64)ReadAcquire64(&Titan.DroppedBusy);
    Health->discarded_session = (UINT64)ReadAcquire64(&Titan.DiscardedSession);
    Health->process_status = Titan.ProcessStatus;
    Health->thread_status = Titan.ThreadStatus;
    Health->image_status = Titan.ImageStatus;
    Health->registry_status = Titan.RegistryStatus;
}

static NTSTATUS TitanConfigure(PFILE_OBJECT File, ULONG Mask, UINT64 Capture)
{
    if ((Mask & ~((ULONG)TITAN_MASK_ALL)) != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    if ((Mask & ~Titan.Available) != 0) {
        return STATUS_NOT_SUPPORTED;
    }

    KIRQL irql;
    KeAcquireSpinLock(&Titan.ConnectionLock, &irql);
    NTSTATUS status = STATUS_FILE_CLOSED;
    if (Titan.Owner == File && TitanCaptureState() == Capture) {
        UINT64 replacement = (Capture & 0xFFFFFFFF00000000ULL) | Mask;
        InterlockedExchange64(&Titan.Capture, (LONG64)replacement);
        status = STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&Titan.ConnectionLock, irql);
    return status;
}

static NTSTATUS TitanModules(ULONG Maximum, TITAN_DRIVER_MODULES *Result, ULONG Output, ULONG_PTR *Written)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!NT_SUCCESS(Titan.ModuleStatus)) return Titan.ModuleStatus;
    if (Maximum == 0 || Maximum > TITAN_DRIVER_MODULE_LIMIT) return STATUS_INVALID_PARAMETER;
    if (Output < sizeof(*Result) + Maximum * sizeof(TITAN_DRIVER_MODULE)) return STATUS_BUFFER_TOO_SMALL;
    ULONG bytes = 0;
    NTSTATUS status = AuxKlibQueryModuleInformation(&bytes, sizeof(AUX_MODULE_EXTENDED_INFO), NULL);
    if (!NT_SUCCESS(status)) return status;
    if (bytes == 0 || bytes % sizeof(AUX_MODULE_EXTENDED_INFO) != 0 ||
        bytes / sizeof(AUX_MODULE_EXTENDED_INFO) > Maximum) return STATUS_BUFFER_TOO_SMALL;
    PAUX_MODULE_EXTENDED_INFO modules = ExAllocatePoolZero(PagedPool, bytes, TITAN_POOL_TAG);
    if (modules == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    ULONG used = bytes;
    UINT64 first = (UINT64)KeQueryPerformanceCounter(NULL).QuadPart;
    status = AuxKlibQueryModuleInformation(&used, sizeof(*modules), modules);
    UINT64 last = (UINT64)KeQueryPerformanceCounter(NULL).QuadPart;
    if (NT_SUCCESS(status) && used <= bytes && used % sizeof(*modules) == 0) {
        ULONG count = used / sizeof(*modules);
        RtlZeroMemory(Result, sizeof(*Result) + count * sizeof(TITAN_DRIVER_MODULE));
        Result->version = TITAN_DRIVER_VERSION;
        Result->size = sizeof(*Result);
        Result->entry_size = sizeof(TITAN_DRIVER_MODULE);
        Result->count = count;
        Result->first_qpc = first;
        Result->last_qpc = last;
        TITAN_DRIVER_MODULE *entries = (TITAN_DRIVER_MODULE *)(Result + 1);
        for (ULONG index = 0; index < count; ++index) {
            const AUX_MODULE_EXTENDED_INFO *source = &modules[index];
            TITAN_DRIVER_MODULE *entry = &entries[index];
            entry->base = (UINT64)(ULONG_PTR)source->BasicInfo.ImageBase;
            entry->image_size = source->ImageSize;
            while (entry->path_bytes < sizeof(source->FullPathName) &&
                   source->FullPathName[entry->path_bytes] != '\0') ++entry->path_bytes;
            RtlCopyMemory(entry->path, source->FullPathName, entry->path_bytes);
        }
        *Written = sizeof(*Result) + count * sizeof(*entries);
    } else if (NT_SUCCESS(status)) {
        status = STATUS_DATA_ERROR;
    }
    ExFreePoolWithTag(modules, TITAN_POOL_TAG);
    return status;
}

static NTSTATUS TitanControl(PIRP Irp, PIO_STACK_LOCATION Stack, ULONG_PTR *Written)
{
    ULONG code = Stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG input = Stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG output = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buffer = Irp->AssociatedIrp.SystemBuffer;
    UNREFERENCED_PARAMETER(input);
    KIRQL irql;
    KeAcquireSpinLock(&Titan.ConnectionLock, &irql);
    BOOLEAN ownsConnection = Titan.Owner == Stack->FileObject && Stack->FileObject != NULL;
    UINT64 capture = TitanCaptureState();
    KeReleaseSpinLock(&Titan.ConnectionLock, irql);
    if (!ownsConnection) {
        return STATUS_FILE_CLOSED;
    }
//     NTSTATUS access = IoValidateDeviceIoControlAccess(Irp, FILE_READ_DATA | FILE_WRITE_DATA);
//     if (!NT_SUCCESS(access)) {
//         return access;
//     }
//     if (code != TITAN_IOCTL_QUERY && code != TITAN_IOCTL_CONFIGURE && code != TITAN_IOCTL_READ &&
//         code != TITAN_IOCTL_TIMING && code != TITAN_IOCTL_MODULES
// #if defined(TITAN_ENABLE_WORKLOAD_STOP)
//         && code != TITAN_IOCTL_STOP_WORKLOAD
// #endif
//         ) {
//         return STATUS_INVALID_DEVICE_REQUEST;
//     }
//     if (input != sizeof(TITAN_DRIVER_REQUEST) || buffer == NULL) {
//         return STATUS_INFO_LENGTH_MISMATCH;
//     }

    TITAN_DRIVER_REQUEST request;
    RtlCopyMemory(&request, buffer, sizeof(request));
    if (request.size != sizeof(request) || request.reserved != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    if (request.version != TITAN_DRIVER_VERSION &&
        !(code == TITAN_IOCTL_QUERY && request.version == 0)) {
        return STATUS_REVISION_MISMATCH;
    }

    switch (code) {
    case TITAN_IOCTL_QUERY:
        if (request.arg != 0) {
            return STATUS_INVALID_PARAMETER;
        }
        if (output < sizeof(TITAN_DRIVER_HEALTH)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        TitanQuery(buffer);
        *Written = sizeof(TITAN_DRIVER_HEALTH);
        return STATUS_SUCCESS;
    case TITAN_IOCTL_CONFIGURE:
        return output == 0 ? TitanConfigure(Stack->FileObject, request.arg, capture) : STATUS_INVALID_PARAMETER;
    case TITAN_IOCTL_MODULES:
        return TitanModules(request.arg, buffer, output, Written);
#if defined(TITAN_ENABLE_WORKLOAD_STOP)
    case TITAN_IOCTL_STOP_WORKLOAD: {
        if (request.arg != 0 || output != 0) return STATUS_INVALID_PARAMETER;
        if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
        UNICODE_STRING service = RTL_CONSTANT_STRING(
            L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\TitanWorkload");
        return ZwUnloadDriver(&service);
    }
#endif
    case TITAN_IOCTL_TIMING: {
        if (request.arg != 0) return STATUS_INVALID_PARAMETER;
        if (output < sizeof(TITAN_DRIVER_TIMING)) return STATUS_BUFFER_TOO_SMALL;
        TITAN_DRIVER_TIMING *timing = buffer;
        RtlZeroMemory(timing, sizeof(*timing));
        timing->version = TITAN_DRIVER_VERSION;
        timing->size = sizeof(*timing);
        timing->qpc_frequency = (UINT64)Titan.QpcFrequency.QuadPart;
        timing->entry_qpc = (UINT64)Titan.EntryQpc.QuadPart;
        timing->ready_qpc = (UINT64)Titan.ReadyQpc.QuadPart;
        timing->lifecycle_buffer_bytes = (UINT64)sizeof(TITAN_SHARD) * Titan.ShardCount;
        *Written = sizeof(*timing);
        return STATUS_SUCCESS;
    }
    case TITAN_IOCTL_READ: {
        if (request.arg == 0 || request.arg > TITAN_DRIVER_MAX_BATCH) {
            return STATUS_INVALID_PARAMETER;
        }
        if (output < sizeof(TITAN_DRIVER_BATCH) + request.arg * sizeof(TITAN_DRIVER_EVENT)) {
            return STATUS_BUFFER_TOO_SMALL;
        }

        TITAN_DRIVER_BATCH *batch = buffer;
        ULONG epoch = TitanEpoch(capture);
        batch->count = TitanReadBatch(epoch, (TITAN_DRIVER_EVENT *)(batch + 1), request.arg);
        batch->event_size = sizeof(TITAN_DRIVER_EVENT);
        batch->size = sizeof(*batch);
        batch->version = TITAN_DRIVER_VERSION;
        batch->epoch = epoch;
        batch->qpc_now = (UINT64)KeQueryPerformanceCounter(NULL).QuadPart;
        *Written = sizeof(*batch) + batch->count * sizeof(TITAN_DRIVER_EVENT);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

_Use_decl_annotations_
NTSTATUS TitanUnsupported(PDEVICE_OBJECT Device, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Device);
    return TitanFinish(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
}

_Use_decl_annotations_
NTSTATUS TitanDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    if (!ExAcquireRundownProtection(&Titan.Rundown)) {
        return TitanFinish(Irp, STATUS_DELETE_PENDING, 0);
    }

    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG_PTR written = 0;
    NTSTATUS status;
    if (TitanIsQueryDevice(Device)) {
        status = TitanQueryDispatch(Irp, stack, &written);
        ExReleaseRundownProtection(&Titan.Rundown);
        return TitanFinish(Irp, status, written);
    }
    if (TitanIsProtectionDevice(Device)) {
        status = TitanProtectionDispatch(Irp, stack, &written);
        ExReleaseRundownProtection(&Titan.Rundown);
        return TitanFinish(Irp, status, written);
    }
    if (TitanIsPacketDevice(Device)) {
        status = TitanPacketDispatch(Irp, stack, &written);
        ExReleaseRundownProtection(&Titan.Rundown);
        return TitanFinish(Irp, status, written);
    }
    switch (stack->MajorFunction) {
    case IRP_MJ_CREATE:
        status = TitanOpen(stack->FileObject);
        if (NT_SUCCESS(status)) {
            written = FILE_OPENED;
        }
        break;
    case IRP_MJ_CLEANUP:
        TitanDisconnect(stack->FileObject);
        status = STATUS_SUCCESS;
        break;
    case IRP_MJ_CLOSE:
        status = STATUS_SUCCESS;
        break;
    case IRP_MJ_DEVICE_CONTROL:
        if (!TitanTryGate(&Titan.ConsumerGate)) {
            status = STATUS_DEVICE_BUSY;
            break;
        }
        status = TitanControl(Irp, stack, &written);
        TitanReleaseGate(&Titan.ConsumerGate);
        break;
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    ExReleaseRundownProtection(&Titan.Rundown);
    return TitanFinish(Irp, status, written);
}

_Use_decl_annotations_
VOID TitanUnload(PDRIVER_OBJECT Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    InterlockedExchange(&Titan.Closing, 1);
    IoDeleteSymbolicLink((PUNICODE_STRING)&TitanLinkName);
    TitanPacketDetach();
    TitanRemoveSources();
    ExWaitForRundownProtectionRelease(&Titan.Rundown);
    TitanQueryDelete();
    TitanProtectionDelete();
    TitanPacketDeleteDevice();
    IoDeleteDevice(Titan.Device);
    TitanFreeBuffers();
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    Titan.EntryQpc = KeQueryPerformanceCounter(&Titan.QpcFrequency);
    ExInitializeDriverRuntime(DrvRtPoolNxOptIn);
    TitanProcessInitialize();
    ExInitializeRundownProtection(&Titan.Rundown);
    KeInitializeSpinLock(&Titan.ConnectionLock);
    Titan.Capture = 1LL << 32;
    NTSTATUS status = TitanAllocateBuffers();
    if (!NT_SUCCESS(status)) {
        return status;
    }

    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i) {
        Driver->MajorFunction[i] = TitanUnsupported;
    }
    Driver->MajorFunction[IRP_MJ_CREATE] = TitanDispatch;
    Driver->MajorFunction[IRP_MJ_CLEANUP] = TitanDispatch;
    Driver->MajorFunction[IRP_MJ_CLOSE] = TitanDispatch;
    Driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = TitanDispatch;
    Driver->DriverUnload = TitanUnload;

    status = IoCreateDeviceSecure(Driver, 0, (PUNICODE_STRING)&TitanDeviceName,
                                  TITAN_DRIVER_DEVICE_TYPE, FILE_DEVICE_SECURE_OPEN,
                                  TRUE, &SDDL_DEVOBJ_SYS_ALL, &TitanSecurityClass, &Titan.Device);
    if (!NT_SUCCESS(status)) {
        TitanFreeBuffers();
        return status;
    }

    status = IoCreateSymbolicLink((PUNICODE_STRING)&TitanLinkName,
                                 (PUNICODE_STRING)&TitanDeviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(Titan.Device);
        TitanFreeBuffers();
        return status;
    }

    status = TitanProtectionInitialize(Driver);
    if (!NT_SUCCESS(status)) {
        IoDeleteSymbolicLink((PUNICODE_STRING)&TitanLinkName);
        IoDeleteDevice(Titan.Device);
        TitanFreeBuffers();
        return status;
    }
    status = TitanQueryInitialize(Driver);
    if (!NT_SUCCESS(status)) {
        TitanProtectionDelete();
        IoDeleteSymbolicLink((PUNICODE_STRING)&TitanLinkName);
        IoDeleteDevice(Titan.Device);
        TitanFreeBuffers();
        return status;
    }

    TitanRegisterSources(Driver, RegistryPath);
    Titan.ModuleStatus = AuxKlibInitialize();
    (VOID)TitanPacketInitialize(Driver);
    Titan.ReadyQpc = KeQueryPerformanceCounter(NULL);
    Titan.Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
