#ifndef TITAN_DRIVER_INTERNAL_H
#define TITAN_DRIVER_INTERNAL_H

#define POOL_ZERO_DOWN_LEVEL_SUPPORT
#include <ntddk.h>
#include <wdmsec.h>
#define TITAN_DRIVER_KERNEL_TYPES
#include "TitanDriver.h"

#define TITAN_SLOT_COUNT 64u
#define TITAN_MAX_SHARDS 256u
#define TITAN_POOL_TAG 'btTT'

typedef struct DECLSPEC_CACHEALIGN TITAN_SHARD {
    volatile LONG Gate;
    ULONG Epoch;
    ULONG Head;
    volatile LONG Used;
    UCHAR AlignmentPadding[SYSTEM_CACHE_ALIGNMENT_SIZE - 4 * sizeof(ULONG)];
    TITAN_DRIVER_EVENT Slots[TITAN_SLOT_COUNT];
} TITAN_SHARD;

typedef struct TITAN_CONTEXT {
    EX_RUNDOWN_REF Rundown;
    PDEVICE_OBJECT Device;
    PFILE_OBJECT Owner;
    KSPIN_LOCK ConnectionLock;
    volatile LONG Closing;
    volatile LONG ConsumerGate;
    volatile LONG64 Capture;
    ULONG NextShard;
    ULONG ShardCount;
    TITAN_SHARD *Shards;
    LARGE_INTEGER QpcFrequency;
    LARGE_INTEGER EntryQpc;
    LARGE_INTEGER ReadyQpc;
    LARGE_INTEGER RegistryCookie;
    ULONG Available;
    NTSTATUS ProcessStatus;
    NTSTATUS ThreadStatus;
    NTSTATUS ImageStatus;
    NTSTATUS RegistryStatus;
    NTSTATUS ModuleStatus;
    volatile LONG64 Attempts;
    volatile LONG64 Enqueued;
    volatile LONG64 DroppedFull;
    volatile LONG64 DroppedBusy;
    volatile LONG64 DiscardedSession;
} TITAN_CONTEXT;

extern TITAN_CONTEXT Titan;

static __forceinline UINT64 TitanCaptureState(VOID)
{
    return (UINT64)ReadAcquire64(&Titan.Capture);
}

static __forceinline ULONG TitanEpoch(UINT64 Capture)
{
    return (ULONG)(Capture >> 32);
}

static __forceinline BOOLEAN TitanTryGate(volatile LONG *Gate)
{
    return InterlockedCompareExchange(Gate, 1, 0) == 0;
}

static __forceinline VOID TitanReleaseGate(volatile LONG *Gate)
{
    InterlockedExchange(Gate, 0);
}

NTSTATUS TitanAllocateBuffers(VOID);
VOID TitanFreeBuffers(VOID);
VOID TitanPublish(UINT64 Capture, TITAN_DRIVER_EVENT *Event, PCUNICODE_STRING Name);
ULONG TitanReadBatch(ULONG Epoch, TITAN_DRIVER_EVENT *Events, ULONG Maximum);
ULONG TitanQueued(VOID);
VOID TitanRegisterSources(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath);
VOID TitanRemoveSources(VOID);
NTSTATUS TitanPacketInitialize(PDRIVER_OBJECT Driver);
VOID TitanPacketDetach(VOID);
VOID TitanPacketDeleteDevice(VOID);
BOOLEAN TitanIsPacketDevice(PDEVICE_OBJECT Device);
NTSTATUS TitanPacketDispatch(PIRP Irp, PIO_STACK_LOCATION Stack, ULONG_PTR *Written);
VOID TitanPacketProcessExit(PEPROCESS Process, HANDLE ProcessId);
NTSTATUS TitanProtectionInitialize(PDRIVER_OBJECT Driver);
VOID TitanProtectionDelete(VOID);
BOOLEAN TitanIsProtectionDevice(PDEVICE_OBJECT Device);
NTSTATUS TitanProtectionDispatch(PIRP Irp, PIO_STACK_LOCATION Stack, ULONG_PTR *Written);
NTSTATUS TitanUnprotectProcess(ULONG ProcessId);
NTSTATUS TitanTerminateProcess(ULONG ProcessId);
NTSTATUS TitanProcessControl(PIRP Irp, PIO_STACK_LOCATION Stack, ULONG_PTR *Written, BOOLEAN QueryOnly);
NTSTATUS TitanNetworkSnapshot(TITAN_DRIVER_NETWORK_SNAPSHOT *Header, ULONG OutputSize, ULONG_PTR *Written);
VOID TitanProcessInitialize(VOID);
NTSTATUS TitanQueryInitialize(PDRIVER_OBJECT Driver);
VOID TitanQueryDelete(VOID);
BOOLEAN TitanIsQueryDevice(PDEVICE_OBJECT Device);
NTSTATUS TitanQueryDispatch(PIRP Irp, PIO_STACK_LOCATION Stack, ULONG_PTR *Written);

#endif
