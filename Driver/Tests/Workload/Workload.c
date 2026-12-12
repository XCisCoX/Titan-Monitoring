/* Demand-start fixture for a dedicated Windows test system. */
#define POOL_ZERO_DOWN_LEVEL_SUPPORT
#include <ntifs.h>
#include <wdmsec.h>

#define DEVICE_TYPE_TEST 0x8006u
#define TEST_RUN CTL_CODE(DEVICE_TYPE_TEST, 0x800, METHOD_BUFFERED, FILE_WRITE_DATA)
#define TEST_RELEASE CTL_CODE(DEVICE_TYPE_TEST, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA)
#define PAGED_TAG 'gPtT'
#define NONPAGED_TAG 'pNtT'
#define RETAINED_TAG 'tRtT'
#define RETAINED_COUNT 4u

DRIVER_INITIALIZE DriverEntry;
DRIVER_DISPATCH WorkloadDispatch;
DRIVER_UNLOAD WorkloadUnload;
KDEFERRED_ROUTINE WorkloadDpc;

DECLARE_CONST_UNICODE_STRING(DeviceName, L"\\Device\\TitanWorkload");
DECLARE_CONST_UNICODE_STRING(LinkName, L"\\DosDevices\\Global\\TitanWorkload");
static const GUID DeviceClass = {0x8064bc18, 0x997d, 0x489e, {0xa8,0xd3,0x52,0xa9,0x39,0x0f,0x9b,0x63}};

static PDEVICE_OBJECT TestDevice;
static EX_RUNDOWN_REF Rundown;
static KEVENT DpcComplete;
static KDPC Dpc;
static volatile LONG Running;
static volatile LONG CpuSink;
static PVOID Retained[RETAINED_COUNT];

static DECLSPEC_NOINLINE VOID WorkloadHotspot(ULONG Seed)
{
    volatile ULONG value = Seed;
    for (ULONG iteration = 0; iteration < 800000; ++iteration) {
        value ^= value << 13;
        value ^= value >> 17;
        value ^= value << 5;
    }
    InterlockedXor(&CpuSink, (LONG)value);
}

static VOID WorkloadThread(PVOID Context)
{
    WorkloadHotspot((ULONG)(ULONG_PTR)Context);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

_Use_decl_annotations_
VOID WorkloadDpc(PKDPC Object, PVOID Context, PVOID Arg1, PVOID Arg2)
{
    UNREFERENCED_PARAMETER(Object);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    KeStallExecutionProcessor(3);
    KeSetEvent(&DpcComplete, IO_NO_INCREMENT, FALSE);
}

static VOID FreeRetained(VOID)
{
    for (ULONG index = 0; index < RETAINED_COUNT; ++index) {
        if (Retained[index] != NULL) {
            ExFreePoolWithTag(Retained[index], RETAINED_TAG);
            Retained[index] = NULL;
        }
    }
}

static DECLSPEC_NOINLINE NTSTATUS ExercisePool(VOID)
{
    for (ULONG index = 0; index < 32; ++index) {
        PVOID paged = ExAllocatePoolZero(PagedPool, 512u + index * 64u, PAGED_TAG);
        PVOID nonpaged = ExAllocatePoolZero(NonPagedPoolNx, 768u + index * 32u, NONPAGED_TAG);
        if (paged != NULL) ExFreePoolWithTag(paged, PAGED_TAG);
        if (nonpaged != NULL) ExFreePoolWithTag(nonpaged, NONPAGED_TAG);
        if (paged == NULL || nonpaged == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    }
    ULONG index;
    for (index = 0; index < RETAINED_COUNT; ++index)
        if (Retained[index] == NULL) break;
    if (index < RETAINED_COUNT) {
        Retained[index] = ExAllocatePoolZero(NonPagedPoolNx, 16u * 1024u, RETAINED_TAG);
        if (Retained[index] == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS ExerciseCpu(VOID)
{
    HANDLE threads[2] = {NULL, NULL};
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS status = STATUS_SUCCESS;
    for (ULONG index = 0; index < RTL_NUMBER_OF(threads); ++index) {
        status = PsCreateSystemThread(&threads[index], SYNCHRONIZE, &attributes, NULL, NULL,
                                      WorkloadThread, (PVOID)(ULONG_PTR)(index + 1));
        if (!NT_SUCCESS(status)) break;
    }
    for (ULONG index = 0; index < RTL_NUMBER_OF(threads); ++index) {
        if (threads[index] != NULL) {
            NT_VERIFY(NT_SUCCESS(ZwWaitForSingleObject(threads[index], FALSE, NULL)));
            ZwClose(threads[index]);
        }
    }
    return status;
}

static NTSTATUS RunWorkload(VOID)
{
    NTSTATUS status = ExerciseCpu();
    if (!NT_SUCCESS(status)) return status;
    status = ExercisePool();
    if (!NT_SUCCESS(status)) return status;
    for (ULONG index = 0; index < 8; ++index) {
        KeClearEvent(&DpcComplete);
        if (!KeInsertQueueDpc(&Dpc, NULL, NULL)) return STATUS_DEVICE_BUSY;
        status = KeWaitForSingleObject(&DpcComplete, Executive, KernelMode, FALSE, NULL);
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS WorkloadDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Device);
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    if (!ExAcquireRundownProtection(&Rundown)) status = STATUS_DELETE_PENDING;
    else {
        switch (stack->MajorFunction) {
        case IRP_MJ_CREATE:
            status = stack->FileObject->FileName.Length == 0 && stack->FileObject->RelatedFileObject == NULL
                ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
            break;
        case IRP_MJ_CLOSE:
        case IRP_MJ_CLEANUP:
            status = STATUS_SUCCESS;
            break;
        case IRP_MJ_DEVICE_CONTROL: {
            ULONG control = stack->Parameters.DeviceIoControl.IoControlCode;
            if (control != TEST_RUN && control != TEST_RELEASE) break;
            if (stack->Parameters.DeviceIoControl.InputBufferLength ||
                stack->Parameters.DeviceIoControl.OutputBufferLength) {
                status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }
            if (KeGetCurrentIrql() != PASSIVE_LEVEL) { status = STATUS_INVALID_DEVICE_STATE; break; }
            if (InterlockedCompareExchange(&Running, 1, 0)) { status = STATUS_DEVICE_BUSY; break; }
            if (control == TEST_RUN) status = RunWorkload();
            else { FreeRetained(); status = STATUS_SUCCESS; }
            InterlockedExchange(&Running, 0);
            break;
        }
        default:
            break;
        }
        ExReleaseRundownProtection(&Rundown);
    }
    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

_Use_decl_annotations_
VOID WorkloadUnload(PDRIVER_OBJECT Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    IoDeleteSymbolicLink((PUNICODE_STRING)&LinkName);
    ExWaitForRundownProtectionRelease(&Rundown);
    KeFlushQueuedDpcs();
    FreeRetained();
    IoDeleteDevice(TestDevice);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);
    ExInitializeDriverRuntime(DrvRtPoolNxOptIn);
    ExInitializeRundownProtection(&Rundown);
    KeInitializeEvent(&DpcComplete, NotificationEvent, FALSE);
    KeInitializeDpc(&Dpc, WorkloadDpc, NULL);
    for (ULONG index = 0; index <= IRP_MJ_MAXIMUM_FUNCTION; ++index)
        Driver->MajorFunction[index] = WorkloadDispatch;
    Driver->DriverUnload = WorkloadUnload;
    NTSTATUS status = IoCreateDeviceSecure(Driver, 0, (PUNICODE_STRING)&DeviceName, DEVICE_TYPE_TEST,
        FILE_DEVICE_SECURE_OPEN, TRUE, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL, &DeviceClass, &TestDevice);
    if (!NT_SUCCESS(status)) return status;
    status = IoCreateSymbolicLink((PUNICODE_STRING)&LinkName, (PUNICODE_STRING)&DeviceName);
    if (!NT_SUCCESS(status)) { IoDeleteDevice(TestDevice); return status; }
    TestDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
