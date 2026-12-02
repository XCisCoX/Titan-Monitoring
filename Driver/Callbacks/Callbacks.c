#include "TitanInternal.h"

static VOID TitanProcessNotify(PEPROCESS Process, HANDLE ProcessId, PPS_CREATE_NOTIFY_INFO Info)
{
    if (!ExAcquireRundownProtection(&Titan.Rundown)) {
        return;
    }

    if (Info == NULL) {
        TitanPacketProcessExit(Process, ProcessId);
    }
    UINT64 capture = TitanCaptureState();
    if ((capture & TITAN_MASK_PROCESS) != 0) {
        TITAN_DRIVER_EVENT event = {0};
        event.pid = (UINT64)(ULONG_PTR)ProcessId;
        if (Info != NULL) {
            event.kind = TITAN_DRIVER_PROCESS_CREATE;
            event.related_pid = (UINT64)(ULONG_PTR)Info->ParentProcessId;
            event.creator_pid = (UINT64)(ULONG_PTR)Info->CreatingThreadId.UniqueProcess;
            event.tid = (UINT64)(ULONG_PTR)Info->CreatingThreadId.UniqueThread;
            event.status = Info->CreationStatus;
            if (Info->FileOpenNameAvailable) {
                event.flags |= TITAN_EVENT_PROCESS_EXACT_OPEN_NAME;
            }
            TitanPublish(capture, &event, Info->ImageFileName);
        } else {
            event.kind = TITAN_DRIVER_PROCESS_EXIT;
            TitanPublish(capture, &event, NULL);
        }
    }
    ExReleaseRundownProtection(&Titan.Rundown);
}

static VOID TitanThreadNotify(HANDLE ProcessId, HANDLE ThreadId, BOOLEAN Create)
{
    if (!ExAcquireRundownProtection(&Titan.Rundown)) {
        return;
    }

    UINT64 capture = TitanCaptureState();
    if ((capture & TITAN_MASK_THREAD) != 0) {
        TITAN_DRIVER_EVENT event = {0};
        event.kind = Create ? TITAN_DRIVER_THREAD_CREATE : TITAN_DRIVER_THREAD_EXIT;
        event.pid = (UINT64)(ULONG_PTR)ProcessId;
        event.tid = (UINT64)(ULONG_PTR)ThreadId;
        TitanPublish(capture, &event, NULL);
    }
    ExReleaseRundownProtection(&Titan.Rundown);
}

static VOID TitanImageNotify(PUNICODE_STRING Name, HANDLE ProcessId, PIMAGE_INFO Info)
{
    if (!ExAcquireRundownProtection(&Titan.Rundown)) {
        return;
    }

    UINT64 capture = TitanCaptureState();
    if ((capture & TITAN_MASK_IMAGE) != 0) {
        TITAN_DRIVER_EVENT event = {0};
        event.kind = TITAN_DRIVER_IMAGE_MAP;
        event.pid = (UINT64)(ULONG_PTR)ProcessId;
        event.value = (UINT64)Info->ImageSize;
        if (Info->SystemModeImage) {
            event.flags |= TITAN_EVENT_KERNEL_IMAGE;
        }
        TitanPublish(capture, &event, Name);
    }
    ExReleaseRundownProtection(&Titan.Rundown);
}

static NTSTATUS TitanRegistryNotify(PVOID Context, PVOID Class, PVOID Argument)
{
    UNREFERENCED_PARAMETER(Context);
    REG_NOTIFY_CLASS kind = (REG_NOTIFY_CLASS)(ULONG_PTR)Class;
    switch (kind) {
    case RegNtPostCreateKeyEx:
    case RegNtPostOpenKeyEx:
    case RegNtPostDeleteKey:
    case RegNtPostSetValueKey:
    case RegNtPostDeleteValueKey:
    case RegNtPostRenameKey:
    case RegNtPostQueryKey:
    case RegNtPostQueryValueKey:
    case RegNtPostEnumerateKey:
    case RegNtPostEnumerateValueKey:
    case RegNtPostFlushKey:
        break;
    default:
        return STATUS_SUCCESS;
    }
    if (Argument == NULL || !ExAcquireRundownProtection(&Titan.Rundown)) {
        return STATUS_SUCCESS;
    }

    UINT64 capture = TitanCaptureState();
    if ((capture & TITAN_MASK_REGISTRY) != 0) {
        const REG_POST_OPERATION_INFORMATION *information = Argument;
        TITAN_DRIVER_EVENT event = {0};
        event.kind = TITAN_DRIVER_REGISTRY_POST;
        event.pid = (UINT64)(ULONG_PTR)PsGetProcessId(PsGetCurrentProcess());
        event.tid = (UINT64)(ULONG_PTR)PsGetCurrentThreadId();
        event.value = (UINT64)kind;
        event.status = information->Status;
        TitanPublish(capture, &event, NULL);
    }
    ExReleaseRundownProtection(&Titan.Rundown);
    return STATUS_SUCCESS;
}

static NTSTATUS TitanRegisterRegistry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    OBJECT_ATTRIBUTES attributes;
    HANDLE key = NULL;
    InitializeObjectAttributes(&attributes, RegistryPath, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, NULL);
    NTSTATUS status = ZwOpenKey(&key, KEY_QUERY_VALUE, &attributes);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    DECLARE_CONST_UNICODE_STRING(valueName, L"RegistryAltitude");
    union {
        KEY_VALUE_PARTIAL_INFORMATION Information;
        WCHAR Alignment;
        UCHAR Storage[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + 32 * sizeof(WCHAR)];
    } value;
    ULONG returned = 0;
    status = ZwQueryValueKey(key, (PUNICODE_STRING)&valueName, KeyValuePartialInformation, &value,
                             sizeof(value.Storage), &returned);
    ZwClose(key);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ULONG bytes = value.Information.DataLength;
    if (value.Information.Type != REG_SZ || bytes < 2 * sizeof(WCHAR) ||
        bytes > 32 * sizeof(WCHAR) || bytes % sizeof(WCHAR) != 0 ||
        returned < FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + bytes) {
        return STATUS_INVALID_PARAMETER;
    }
    WCHAR name[32];
    RtlCopyMemory(name, value.Information.Data, bytes);
    ULONG chars = bytes / sizeof(WCHAR) - 1;
    if (name[chars] != L'\0') {
        return STATUS_INVALID_PARAMETER;
    }
    BOOLEAN decimal = FALSE;
    for (ULONG i = 0; i < chars; ++i) {
        WCHAR ch = name[i];
        if (ch == L'.' && i != 0 && i + 1 != chars && !decimal) {
            decimal = TRUE;
        } else if (ch < L'0' || ch > L'9') {
            return STATUS_INVALID_PARAMETER;
        }
    }
    UNICODE_STRING altitude;
    RtlInitUnicodeString(&altitude, name);
    return CmRegisterCallbackEx(TitanRegistryNotify, &altitude, Driver, NULL,
                                &Titan.RegistryCookie, NULL);
}

VOID TitanRegisterSources(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    Titan.ProcessStatus = PsSetCreateProcessNotifyRoutineEx(TitanProcessNotify, FALSE);
    if (NT_SUCCESS(Titan.ProcessStatus)) {
        Titan.Available |= TITAN_MASK_PROCESS;
    }
    Titan.ThreadStatus = PsSetCreateThreadNotifyRoutine(TitanThreadNotify);
    if (NT_SUCCESS(Titan.ThreadStatus)) {
        Titan.Available |= TITAN_MASK_THREAD;
    }
    Titan.ImageStatus = PsSetLoadImageNotifyRoutine(TitanImageNotify);
    if (NT_SUCCESS(Titan.ImageStatus)) {
        Titan.Available |= TITAN_MASK_IMAGE;
    }
    Titan.RegistryStatus = TitanRegisterRegistry(Driver, RegistryPath);
    if (NT_SUCCESS(Titan.RegistryStatus)) {
        Titan.Available |= TITAN_MASK_REGISTRY;
    }
}

VOID TitanRemoveSources(VOID)
{
    if ((Titan.Available & TITAN_MASK_REGISTRY) != 0) {
        NT_VERIFY(NT_SUCCESS(CmUnRegisterCallback(Titan.RegistryCookie)));
    }
    if ((Titan.Available & TITAN_MASK_IMAGE) != 0) {
        NT_VERIFY(NT_SUCCESS(PsRemoveLoadImageNotifyRoutine(TitanImageNotify)));
    }
    if ((Titan.Available & TITAN_MASK_THREAD) != 0) {
        NT_VERIFY(NT_SUCCESS(PsRemoveCreateThreadNotifyRoutine(TitanThreadNotify)));
    }
    if ((Titan.Available & TITAN_MASK_PROCESS) != 0) {
        NT_VERIFY(NT_SUCCESS(PsSetCreateProcessNotifyRoutineEx(TitanProcessNotify, TRUE)));
    }
}
