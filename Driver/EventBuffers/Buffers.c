#include "TitanInternal.h"

NTSTATUS TitanAllocateBuffers(VOID)
{
    ULONG processors = KeQueryMaximumProcessorCountEx(ALL_PROCESSOR_GROUPS);
    if (processors == 0) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Titan.ShardCount = min(processors, TITAN_MAX_SHARDS);
    Titan.Shards = ExAllocatePoolZero(NonPagedPoolNx,
                                     sizeof(TITAN_SHARD) * Titan.ShardCount,
                                     TITAN_POOL_TAG);
    return Titan.Shards != NULL ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

VOID TitanFreeBuffers(VOID)
{
    if (Titan.Shards != NULL) {
        ExFreePoolWithTag(Titan.Shards, TITAN_POOL_TAG);
        Titan.Shards = NULL;
    }
}

static VOID TitanResetOldShard(TITAN_SHARD *Shard, ULONG Epoch)
{
    if (Shard->Epoch != Epoch) {
        if (Shard->Used != 0) {
            InterlockedAdd64(&Titan.DiscardedSession, Shard->Used);
        }
        Shard->Head = 0;
        WriteRelease(&Shard->Used, 0);
        Shard->Epoch = Epoch;
    }
}

VOID TitanPublish(UINT64 Capture, TITAN_DRIVER_EVENT *Event, PCUNICODE_STRING Name)
{
    PROCESSOR_NUMBER processor;
    ULONG epoch = TitanEpoch(Capture);
    Event->qpc = (UINT64)KeQueryPerformanceCounter(NULL).QuadPart;
    Event->cpu_index = KeGetCurrentProcessorNumberEx(&processor);
    Event->cpu_group = processor.Group;
    Event->cpu_number = processor.Number;
    Event->sequence = (UINT64)InterlockedIncrement64(&Titan.Attempts);

    if (Name != NULL && Name->Buffer != NULL) {
        SIZE_T chars = Name->Length / sizeof(WCHAR);
        if (chars > TITAN_DRIVER_NAME_CHARS) {
            chars = TITAN_DRIVER_NAME_CHARS;
            if (Name->Buffer[chars - 1] >= 0xD800 && Name->Buffer[chars - 1] <= 0xDBFF) {
                --chars;
            }
            Event->flags |= TITAN_EVENT_NAME_TRUNCATED;
        }
        Event->name_chars = (USHORT)chars;
        RtlCopyMemory(Event->name, Name->Buffer, chars * sizeof(WCHAR));
    }

    TITAN_SHARD *shard = &Titan.Shards[Event->cpu_index % Titan.ShardCount];
    if (!TitanTryGate(&shard->Gate)) {
        InterlockedIncrement64(&Titan.DroppedBusy);
        return;
    }

    if (TitanCaptureState() != Capture) {
        InterlockedIncrement64(&Titan.DiscardedSession);
    } else {
        TitanResetOldShard(shard, epoch);
        ULONG used = (ULONG)shard->Used;
        if (used == TITAN_SLOT_COUNT) {
            InterlockedIncrement64(&Titan.DroppedFull);
        } else {
            ULONG tail = (shard->Head + used) % TITAN_SLOT_COUNT;
            shard->Slots[tail] = *Event;
            InterlockedIncrement64(&Titan.Enqueued);
            WriteRelease(&shard->Used, (LONG)(used + 1));
        }
    }
    TitanReleaseGate(&shard->Gate);
}

ULONG TitanReadBatch(ULONG Epoch, TITAN_DRIVER_EVENT *Events, ULONG Maximum)
{
    ULONG count = 0;
    ULONG misses = 0;
    while (count < Maximum && misses < Titan.ShardCount) {
        TITAN_SHARD *shard = &Titan.Shards[Titan.NextShard];
        Titan.NextShard = (Titan.NextShard + 1) % Titan.ShardCount;
        ++misses;
        if (!TitanTryGate(&shard->Gate)) {
            continue;
        }
        if (TitanEpoch(TitanCaptureState()) != Epoch) {
            TitanReleaseGate(&shard->Gate);
            break;
        }

        TitanResetOldShard(shard, Epoch);
        LONG used = shard->Used;
        if (used != 0) {
            Events[count++] = shard->Slots[shard->Head];
            shard->Head = (shard->Head + 1) % TITAN_SLOT_COUNT;
            WriteRelease(&shard->Used, used - 1);
            misses = 0;
        }
        TitanReleaseGate(&shard->Gate);
    }
    return count;
}

ULONG TitanQueued(VOID)
{
    ULONG queued = 0;
    for (ULONG i = 0; i < Titan.ShardCount; ++i) {
        queued += (ULONG)ReadAcquire(&Titan.Shards[i].Used);
    }
    return queued;
}
