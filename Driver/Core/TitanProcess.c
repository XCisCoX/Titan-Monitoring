#include <ntifs.h>
#include "TitanInternal.h"

#define TITAN_PROCESS_POOL_TAG 'tPrT'
#define TITAN_SYSTEM_PROCESS_INFORMATION_CLASS 5u

#ifndef PROCESS_QUERY_LIMITED_INFORMATION
#define PROCESS_QUERY_LIMITED_INFORMATION 0x1000u
#endif

typedef struct _TITAN_SYSTEM_THREAD_INFORMATION {
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER CreateTime;
    ULONG WaitTime;
    PVOID StartAddress;
    CLIENT_ID ClientId;
    KPRIORITY Priority;
    LONG BasePriority;
    ULONG ContextSwitches;
    ULONG ThreadState;
    ULONG WaitReason;
} TITAN_SYSTEM_THREAD_INFORMATION, *PTITAN_SYSTEM_THREAD_INFORMATION;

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
    TITAN_SYSTEM_THREAD_INFORMATION Threads[1];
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

NTKERNELAPI
NTSTATUS
PsSuspendProcess(
    _In_ PEPROCESS Process
    );

NTKERNELAPI
NTSTATUS
PsResumeProcess(
    _In_ PEPROCESS Process
    );

NTSYSCALLAPI
NTSTATUS
NTAPI
ZwOpenThread(
    _Out_ PHANDLE ThreadHandle,
    _In_ ACCESS_MASK DesiredAccess,
    _In_ POBJECT_ATTRIBUTES ObjectAttributes,
    _In_ PCLIENT_ID ClientId
    );

typedef NTSTATUS (NTAPI *TITAN_SUSPEND_THREAD)(HANDLE ThreadHandle, PULONG PreviousSuspendCount);
typedef NTSTATUS (NTAPI *TITAN_RESUME_THREAD)(HANDLE ThreadHandle, PULONG PreviousSuspendCount);

static TITAN_SUSPEND_THREAD TitanSuspendThread;
static TITAN_RESUME_THREAD TitanResumeThread;

static PVOID TitanResolveRoutine(_In_ PCWSTR Name)
{
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, Name);
    return MmGetSystemRoutineAddress(&name);
}

VOID TitanProcessInitialize(VOID)
{
    TitanSuspendThread = (TITAN_SUSPEND_THREAD)TitanResolveRoutine(L"ZwSuspendThread");
    if (TitanSuspendThread == NULL) {
        TitanSuspendThread = (TITAN_SUSPEND_THREAD)TitanResolveRoutine(L"PsSuspendThread");
    }
    TitanResumeThread = (TITAN_RESUME_THREAD)TitanResolveRoutine(L"ZwResumeThread");
    if (TitanResumeThread == NULL) {
        TitanResumeThread = (TITAN_RESUME_THREAD)TitanResolveRoutine(L"PsResumeThread");
    }
}

static NTSTATUS TitanQueryProcesses(_Out_ PTITAN_SYSTEM_PROCESS_INFORMATION *Processes,
                                    _Out_ PULONG BufferSize)
{
    ULONG size = 0;
    NTSTATUS status = ZwQuerySystemInformation(TITAN_SYSTEM_PROCESS_INFORMATION_CLASS, NULL, 0, &size);
    if (status != STATUS_INFO_LENGTH_MISMATCH || size == 0) {
        return status == STATUS_SUCCESS ? STATUS_INVALID_BUFFER_SIZE : status;
    }

    PTITAN_SYSTEM_PROCESS_INFORMATION processes = ExAllocatePoolZero(
        NonPagedPoolNx, (SIZE_T)size * 2u, TITAN_PROCESS_POOL_TAG);
    if (processes == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = ZwQuerySystemInformation(TITAN_SYSTEM_PROCESS_INFORMATION_CLASS, processes, size * 2u, NULL);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(processes, TITAN_PROCESS_POOL_TAG);
        return status;
    }
    *Processes = processes;
    *BufferSize = size * 2u;
    return STATUS_SUCCESS;
}

static VOID TitanCopyUnicode(_In_opt_ PCUNICODE_STRING Source,
                             _Out_writes_(Capacity) UINT16 *Destination,
                             _In_ ULONG Capacity,
                             _Out_ UINT32 *Characters)
{
    *Characters = 0;
    if (Source == NULL || Source->Buffer == NULL || Source->Length == 0 || Capacity == 0) {
        Destination[0] = 0;
        return;
    }
    ULONG chars = Source->Length / sizeof(WCHAR);
    if (chars >= Capacity) {
        chars = Capacity - 1;
    }
    RtlCopyMemory(Destination, Source->Buffer, chars * sizeof(WCHAR));
    Destination[chars] = 0;
    *Characters = chars;
}

static VOID TitanReadProtection(_In_ HANDLE ProcessHandle, _Out_ UCHAR *Level)
{
    *Level = 0;
    (VOID)ZwQueryInformationProcess(ProcessHandle, ProcessProtectionInformation,
                                    Level, sizeof(*Level), NULL);
}

static VOID TitanReadImagePath(_In_ HANDLE ProcessHandle, _Inout_ TITAN_DRIVER_PROCESS *Record)
{
    WCHAR path[TITAN_DRIVER_PATH_CHARS];
    UNICODE_STRING value;
    value.Buffer = path;
    value.Length = 0;
    value.MaximumLength = sizeof(path);

    const NTSTATUS status = ZwQueryInformationProcess(
        ProcessHandle, ProcessImageFileName, &value, sizeof(path), NULL);
    if (NT_SUCCESS(status) && value.Buffer != NULL && value.Length != 0) {
        ULONG chars = value.Length / sizeof(WCHAR);
        if (chars >= TITAN_DRIVER_PATH_CHARS) {
            chars = TITAN_DRIVER_PATH_CHARS - 1;
        }
        RtlCopyMemory(Record->path, value.Buffer, chars * sizeof(WCHAR));
        Record->path[chars] = 0;
        Record->path_chars = chars;
    }
}

static NTSTATUS TitanFillProcessRecord(_In_ PTITAN_SYSTEM_PROCESS_INFORMATION Entry,
                                       _Inout_ TITAN_DRIVER_PROCESS *Record)
{
    RtlZeroMemory(Record, sizeof(*Record));
    Record->pid = (UINT64)(ULONG_PTR)Entry->UniqueProcessId;
    Record->parent_pid = (UINT64)(ULONG_PTR)Entry->InheritedFromUniqueProcessId;
    Record->creation = (UINT64)Entry->CreateTime.QuadPart;
    Record->kernel_time = (UINT64)Entry->KernelTime.QuadPart;
    Record->user_time = (UINT64)Entry->UserTime.QuadPart;
    Record->read_bytes = (UINT64)Entry->ReadTransferCount.QuadPart;
    Record->write_bytes = (UINT64)Entry->WriteTransferCount.QuadPart;
    Record->other_bytes = (UINT64)Entry->OtherTransferCount.QuadPart;
    Record->working_set = (UINT64)Entry->WorkingSetSize;
    Record->private_bytes = (UINT64)Entry->PrivatePageCount * PAGE_SIZE;
    Record->virtual_bytes = (UINT64)Entry->VirtualSize;
    Record->thread_count = Entry->NumberOfThreads;
    Record->handle_count = Entry->HandleCount;
    Record->session_id = Entry->SessionId;
    TitanCopyUnicode(&Entry->ImageName, Record->name, TITAN_DRIVER_NAME_CHARS, &Record->name_chars);

    OBJECT_ATTRIBUTES attributes;
    CLIENT_ID clientId;
    HANDLE processHandle = NULL;
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    clientId.UniqueProcess = Entry->UniqueProcessId;
    clientId.UniqueThread = NULL;
    const NTSTATUS status = ZwOpenProcess(
        &processHandle, PROCESS_QUERY_LIMITED_INFORMATION, &attributes, &clientId);
    if (NT_SUCCESS(status)) {
        UCHAR protection = 0;
        TitanReadProtection(processHandle, &protection);
        Record->protection = protection;
        if (protection != 0) {
            Record->flags |= TITAN_PROCESS_FLAG_PROTECTED;
            if ((protection & 7u) == 1u) {
                Record->flags |= TITAN_PROCESS_FLAG_PPL;
            }
        }
        TitanReadImagePath(processHandle, Record);
        ZwClose(processHandle);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS TitanProcessSnapshot(_Out_ TITAN_DRIVER_PROCESS_SNAPSHOT *Header,
                                     _In_ ULONG OutputSize,
                                     _Out_ ULONG_PTR *Written)
{
    if (OutputSize < sizeof(*Header)) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    const ULONG capacity = (OutputSize - sizeof(*Header)) / sizeof(TITAN_DRIVER_PROCESS);
    if (capacity == 0) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    PTITAN_SYSTEM_PROCESS_INFORMATION processes = NULL;
    ULONG bufferSize = 0;
    NTSTATUS status = TitanQueryProcesses(&processes, &bufferSize);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    TITAN_DRIVER_PROCESS *records = (TITAN_DRIVER_PROCESS *)(Header + 1);
    ULONG count = 0;
    PTITAN_SYSTEM_PROCESS_INFORMATION entry = processes;
    for (;;) {
        if (count == capacity || count == TITAN_DRIVER_PROCESS_LIMIT) {
            break;
        }
        if (entry->UniqueProcessId != NULL) {
            (VOID)TitanFillProcessRecord(entry, &records[count]);
            ++count;
        }
        if (entry->NextEntryOffset == 0) {
            break;
        }
        entry = (PTITAN_SYSTEM_PROCESS_INFORMATION)((PUCHAR)entry + entry->NextEntryOffset);
    }

    LARGE_INTEGER frequency;
    const LARGE_INTEGER now = KeQueryPerformanceCounter(&frequency);
    RtlZeroMemory(Header, sizeof(*Header));
    Header->version = TITAN_DRIVER_VERSION;
    Header->size = sizeof(*Header);
    Header->count = count;
    Header->entry_size = sizeof(TITAN_DRIVER_PROCESS);
    Header->qpc_frequency = (UINT64)frequency.QuadPart;
    Header->qpc_now = (UINT64)now.QuadPart;
    *Written = sizeof(*Header) + count * sizeof(TITAN_DRIVER_PROCESS);

    ExFreePoolWithTag(processes, TITAN_PROCESS_POOL_TAG);
    return STATUS_SUCCESS;
}

static NTSTATUS TitanThreadSnapshot(_In_ ULONG FilterPid,
                                    _Out_ TITAN_DRIVER_THREAD_SNAPSHOT *Header,
                                    _In_ ULONG OutputSize,
                                    _Out_ ULONG_PTR *Written)
{
    if (OutputSize < sizeof(*Header)) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    const ULONG capacity = (OutputSize - sizeof(*Header)) / sizeof(TITAN_DRIVER_THREAD);
    if (capacity == 0) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    PTITAN_SYSTEM_PROCESS_INFORMATION processes = NULL;
    ULONG bufferSize = 0;
    NTSTATUS status = TitanQueryProcesses(&processes, &bufferSize);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    TITAN_DRIVER_THREAD *records = (TITAN_DRIVER_THREAD *)(Header + 1);
    ULONG count = 0;
    PTITAN_SYSTEM_PROCESS_INFORMATION entry = processes;
    for (;;) {
        const ULONG pid = (ULONG)(ULONG_PTR)entry->UniqueProcessId;
        if (entry->UniqueProcessId != NULL && (FilterPid == 0 || pid == FilterPid)) {
            PTITAN_SYSTEM_THREAD_INFORMATION threads =
                (PTITAN_SYSTEM_THREAD_INFORMATION)((PUCHAR)entry + FIELD_OFFSET(TITAN_SYSTEM_PROCESS_INFORMATION, Threads));
            for (ULONG index = 0; index < entry->NumberOfThreads && count < capacity &&
                 count < TITAN_DRIVER_THREAD_LIMIT; ++index) {
                TITAN_DRIVER_THREAD *record = &records[count++];
                RtlZeroMemory(record, sizeof(*record));
                record->pid = pid;
                record->tid = (UINT64)(ULONG_PTR)threads[index].ClientId.UniqueThread;
                record->creation = (UINT64)threads[index].CreateTime.QuadPart;
                record->kernel_time = (UINT64)threads[index].KernelTime.QuadPart;
                record->user_time = (UINT64)threads[index].UserTime.QuadPart;
                record->state = threads[index].ThreadState;
                record->wait_reason = threads[index].WaitReason;
                record->priority = threads[index].Priority;
                record->base_priority = threads[index].BasePriority;
                record->context_switches = threads[index].ContextSwitches;
            }
        }
        if (count == capacity || count == TITAN_DRIVER_THREAD_LIMIT || entry->NextEntryOffset == 0) {
            break;
        }
        entry = (PTITAN_SYSTEM_PROCESS_INFORMATION)((PUCHAR)entry + entry->NextEntryOffset);
    }

    LARGE_INTEGER frequency;
    const LARGE_INTEGER now = KeQueryPerformanceCounter(&frequency);
    RtlZeroMemory(Header, sizeof(*Header));
    Header->version = TITAN_DRIVER_VERSION;
    Header->size = sizeof(*Header);
    Header->count = count;
    Header->entry_size = sizeof(TITAN_DRIVER_THREAD);
    Header->qpc_frequency = (UINT64)frequency.QuadPart;
    Header->qpc_now = (UINT64)now.QuadPart;
    *Written = sizeof(*Header) + count * sizeof(TITAN_DRIVER_THREAD);

    ExFreePoolWithTag(processes, TITAN_PROCESS_POOL_TAG);
    return STATUS_SUCCESS;
}

static BOOLEAN TitanProcessMatches(_In_ PEPROCESS Process, _In_ UINT64 Creation)
{
    if (Creation != 0 && (UINT64)PsGetProcessCreateTimeQuadPart(Process) != Creation) {
        return FALSE;
    }
    return PsGetProcessExitStatus(Process) == STATUS_PENDING;
}

static NTSTATUS TitanProcessAction(_In_ const TITAN_DRIVER_ACTION *Action)
{
    if (Action->pid == 0 || Action->pid == HandleToULong(PsGetCurrentProcessId())) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Action->action != TITAN_ACTION_TERMINATE && Action->action != TITAN_ACTION_SUSPEND &&
        Action->action != TITAN_ACTION_RESUME) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Action->tid != 0) {
        return STATUS_INVALID_PARAMETER;
    }

    PEPROCESS process = NULL;
    NTSTATUS status = PsLookupProcessByProcessId(ULongToHandle(Action->pid), &process);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (!TitanProcessMatches(process, Action->creation)) {
        ObDereferenceObject(process);
        return STATUS_PROCESS_IS_TERMINATING;
    }

    if (Action->action == TITAN_ACTION_TERMINATE) {
        ObDereferenceObject(process);
        return TitanTerminateProcess(Action->pid);
    }
    status = Action->action == TITAN_ACTION_SUSPEND ?
        PsSuspendProcess(process) : PsResumeProcess(process);
    ObDereferenceObject(process);
    return status;
}

static NTSTATUS TitanThreadAction(_In_ const TITAN_DRIVER_ACTION *Action)
{
    if (Action->pid == 0 || Action->tid == 0 ||
        (Action->action != TITAN_ACTION_SUSPEND && Action->action != TITAN_ACTION_RESUME)) {
        return STATUS_INVALID_PARAMETER;
    }

    PETHREAD thread = NULL;
    NTSTATUS status = PsLookupThreadByThreadId(ULongToHandle(Action->tid), &thread);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((UINT64)(ULONG_PTR)PsGetThreadProcessId(thread) != Action->pid ||
        (Action->creation != 0 && (UINT64)PsGetThreadCreateTime(thread) != Action->creation)) {
        ObDereferenceObject(thread);
        return STATUS_PROCESS_IS_TERMINATING;
    }
    ObDereferenceObject(thread);

    OBJECT_ATTRIBUTES attributes;
    CLIENT_ID clientId;
    HANDLE threadHandle = NULL;
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    clientId.UniqueProcess = ULongToHandle(Action->pid);
    clientId.UniqueThread = ULongToHandle(Action->tid);
    status = ZwOpenThread(&threadHandle, THREAD_SUSPEND_RESUME | THREAD_QUERY_LIMITED_INFORMATION,
                          &attributes, &clientId);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (Action->action == TITAN_ACTION_SUSPEND) {
        status = TitanSuspendThread != NULL ?
            TitanSuspendThread(threadHandle, NULL) : STATUS_NOT_IMPLEMENTED;
    } else {
        status = TitanResumeThread != NULL ?
            TitanResumeThread(threadHandle, NULL) : STATUS_NOT_IMPLEMENTED;
    }
    ZwClose(threadHandle);
    return status;
}

NTSTATUS TitanProcessControl(_In_ PIRP Irp, _In_ PIO_STACK_LOCATION Stack, _Out_ ULONG_PTR *Written)
{
    const ULONG code = Stack->Parameters.DeviceIoControl.IoControlCode;
    const ULONG input = Stack->Parameters.DeviceIoControl.InputBufferLength;
    const ULONG output = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buffer = Irp->AssociatedIrp.SystemBuffer;

    *Written = 0;
    if (code == TITAN_IOCTL_PROCESS_SNAPSHOT || code == TITAN_IOCTL_THREAD_SNAPSHOT ||
        code == TITAN_IOCTL_NETWORK_SNAPSHOT) {
        if (Stack->FileObject == NULL || !Stack->FileObject->ReadAccess) {
            return STATUS_ACCESS_DENIED;
        }
    } else {
        if (Stack->FileObject == NULL || !Stack->FileObject->WriteAccess) {
            return STATUS_ACCESS_DENIED;
        }
    }

    if (code == TITAN_IOCTL_PROCESS_ACTION) {
        if (input != sizeof(TITAN_DRIVER_ACTION) || output != 0 || buffer == NULL) {
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        TITAN_DRIVER_ACTION action;
        RtlCopyMemory(&action, buffer, sizeof(action));
        if (action.version != TITAN_DRIVER_VERSION || action.size != sizeof(action) ||
            action.reserved != 0) {
            return STATUS_INVALID_PARAMETER;
        }
        return action.tid == 0 ? TitanProcessAction(&action) : TitanThreadAction(&action);
    }

    if (input != sizeof(TITAN_DRIVER_REQUEST) || buffer == NULL) {
        return STATUS_INFO_LENGTH_MISMATCH;
    }
    TITAN_DRIVER_REQUEST request;
    RtlCopyMemory(&request, buffer, sizeof(request));
    if (request.version != TITAN_DRIVER_VERSION || request.size != sizeof(request) ||
        request.reserved != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    if (code == TITAN_IOCTL_PROCESS_SNAPSHOT) {
        return TitanProcessSnapshot(buffer, output, Written);
    }
    if (code == TITAN_IOCTL_THREAD_SNAPSHOT) {
        return TitanThreadSnapshot(request.arg, buffer, output, Written);
    }
    if (code == TITAN_IOCTL_NETWORK_SNAPSHOT) {
        return TitanNetworkSnapshot(buffer, output, Written);
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}
