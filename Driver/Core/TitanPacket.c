#include <ntifs.h>
#include "TitanInternal.h"
#include "TitanPacket.h"

#define NDIS620
#pragma warning(push)
#pragma warning(disable: 4324) /* WDK NDIS structures include explicit cache alignment. */
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>
#pragma warning(pop)

#define TITAN_PACKET_BUCKETS 64u
#define TITAN_PACKET_WAYS 8u
#define TITAN_PACKET_SLOTS 128u
#define TITAN_PACKET_INDICATION_LIMIT 8u
#define TITAN_NETWORK_SLOTS 256u

typedef struct TITAN_NETWORK_COUNTER {
    volatile LONG64 Pid;
    volatile LONG64 Incoming;
    volatile LONG64 Outgoing;
} TITAN_NETWORK_COUNTER;

static TITAN_NETWORK_COUNTER TitanNetworkCounters[TITAN_NETWORK_SLOTS];

typedef struct TITAN_PACKET_TUPLE {
    UINT16 LocalPort;
    UINT16 RemotePort;
    UINT16 Family;
    UINT16 Protocol;
    UCHAR Local[16];
    UCHAR Remote[16];
} TITAN_PACKET_TUPLE;

typedef struct TITAN_PACKET_FLOW {
    UINT64 Handle;
    UINT64 Endpoint;
    UINT64 MapEpoch;
    ULONG Generation;
    TITAN_PACKET_TUPLE Tuple;
} TITAN_PACKET_FLOW;

typedef struct TITAN_PACKET_LAYER {
    UINT16 LayerId;
    UINT16 Family;
    UINT16 Protocol;
    UINT16 LocalAddress;
    UINT16 RemoteAddress;
    UINT16 LocalPort;
    UINT16 RemotePort;
    UINT16 Direction;
    UINT16 ProtocolField;
} TITAN_PACKET_LAYER;

typedef struct TITAN_PACKET_CALLOUT {
    GUID Key;
    const GUID *Layer;
    UINT32 RuntimeId;
} TITAN_PACKET_CALLOUT;

typedef struct TITAN_PACKET_STATE {
    PDEVICE_OBJECT Device;
    HANDLE Engine;
    PFILE_OBJECT Owner;
    PEPROCESS Target;
    FAST_MUTEX Control;
    BOOLEAN Linked;
    NTSTATUS Status;
    ULONG Generation;
    ULONG QueueGeneration;
    volatile LONG SnapLength;
    volatile LONG QueueGate;
    volatile LONG MapGates[TITAN_PACKET_BUCKETS];
    volatile LONG64 ActiveTarget;
    volatile LONG64 TargetCreation;
    volatile LONG64 MapEpochs[TITAN_PACKET_BUCKETS];
    volatile LONG64 Drops;
    UINT64 DropBase;
    UINT64 Sequence;
    ULONG Head;
    ULONG Used;
    TITAN_PACKET_FLOW Flows[TITAN_PACKET_BUCKETS][TITAN_PACKET_WAYS];
    TITAN_PACKET_RECORD Ring[TITAN_PACKET_SLOTS];
} TITAN_PACKET_STATE;

static TITAN_PACKET_STATE Packets;

DECLARE_CONST_UNICODE_STRING(TitanPacketDeviceName, L"\\Device\\TitanPackets");
DECLARE_CONST_UNICODE_STRING(TitanPacketLinkName, L"\\DosDevices\\Global\\TitanPackets");

static const GUID TitanPacketSecurityClass =
    {0x13eef0f7, 0x8c05, 0x4292, {0xa8, 0x79, 0xc3, 0x17, 0xed, 0x01, 0x3e, 0xa2}};
static const GUID TitanPacketSublayer =
    {0x13eef0f8, 0x8c05, 0x4292, {0xa8, 0x79, 0xc3, 0x17, 0xed, 0x01, 0x3e, 0xa2}};

static TITAN_PACKET_CALLOUT TitanPacketCallouts[] = {
    {{0xe595c5e0, 0x33e7, 0x480d, {0xb2, 0x8a, 0xd4, 0x3e, 0x54, 0x7d, 0x79, 0x31}}, &FWPM_LAYER_ALE_FLOW_ESTABLISHED_V4, 0},
    {{0xe595c5e1, 0x33e7, 0x480d, {0xb2, 0x8a, 0xd4, 0x3e, 0x54, 0x7d, 0x79, 0x31}}, &FWPM_LAYER_ALE_FLOW_ESTABLISHED_V6, 0},
    {{0xe595c5e2, 0x33e7, 0x480d, {0xb2, 0x8a, 0xd4, 0x3e, 0x54, 0x7d, 0x79, 0x31}}, &FWPM_LAYER_STREAM_PACKET_V4, 0},
    {{0xe595c5e3, 0x33e7, 0x480d, {0xb2, 0x8a, 0xd4, 0x3e, 0x54, 0x7d, 0x79, 0x31}}, &FWPM_LAYER_STREAM_PACKET_V6, 0},
    {{0xe595c5e4, 0x33e7, 0x480d, {0xb2, 0x8a, 0xd4, 0x3e, 0x54, 0x7d, 0x79, 0x31}}, &FWPM_LAYER_DATAGRAM_DATA_V4, 0},
    {{0xe595c5e5, 0x33e7, 0x480d, {0xb2, 0x8a, 0xd4, 0x3e, 0x54, 0x7d, 0x79, 0x31}}, &FWPM_LAYER_DATAGRAM_DATA_V6, 0},
    {{0xe595c5e6, 0x33e7, 0x480d, {0xb2, 0x8a, 0xd4, 0x3e, 0x54, 0x7d, 0x79, 0x31}}, &FWPM_LAYER_ALE_ENDPOINT_CLOSURE_V4, 0},
    {{0xe595c5e7, 0x33e7, 0x480d, {0xb2, 0x8a, 0xd4, 0x3e, 0x54, 0x7d, 0x79, 0x31}}, &FWPM_LAYER_ALE_ENDPOINT_CLOSURE_V6, 0}
};

#define TITAN_PACKET_LAYOUT(Layer, Family, Protocol, Direction, ProtocolField)                 \
    {FWPS_LAYER_##Layer, Family, Protocol, FWPS_FIELD_##Layer##_IP_LOCAL_ADDRESS,                \
     FWPS_FIELD_##Layer##_IP_REMOTE_ADDRESS, FWPS_FIELD_##Layer##_IP_LOCAL_PORT,                \
     FWPS_FIELD_##Layer##_IP_REMOTE_PORT, Direction, ProtocolField}

static const TITAN_PACKET_LAYER TitanPacketLayers[] = {
    TITAN_PACKET_LAYOUT(ALE_FLOW_ESTABLISHED_V4, 4, 0, MAXUSHORT, FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_PROTOCOL),
    TITAN_PACKET_LAYOUT(ALE_FLOW_ESTABLISHED_V6, 6, 0, MAXUSHORT, FWPS_FIELD_ALE_FLOW_ESTABLISHED_V6_IP_PROTOCOL),
    TITAN_PACKET_LAYOUT(STREAM_PACKET_V4, 4, 6, FWPS_FIELD_STREAM_PACKET_V4_DIRECTION, MAXUSHORT),
    TITAN_PACKET_LAYOUT(STREAM_PACKET_V6, 6, 6, FWPS_FIELD_STREAM_PACKET_V6_DIRECTION, MAXUSHORT),
    TITAN_PACKET_LAYOUT(DATAGRAM_DATA_V4, 4, 17, FWPS_FIELD_DATAGRAM_DATA_V4_DIRECTION, FWPS_FIELD_DATAGRAM_DATA_V4_IP_PROTOCOL),
    TITAN_PACKET_LAYOUT(DATAGRAM_DATA_V6, 6, 17, FWPS_FIELD_DATAGRAM_DATA_V6_DIRECTION, FWPS_FIELD_DATAGRAM_DATA_V6_IP_PROTOCOL)
};

#undef TITAN_PACKET_LAYOUT

static const FWP_VALUE0 *TitanPacketField(const FWPS_INCOMING_VALUES0 *Values, UINT16 Index, FWP_DATA_TYPE Type)
{
    if (Index >= Values->valueCount || Values->incomingValue == NULL ||
        Values->incomingValue[Index].value.type != Type) {
        return NULL;
    }
    return &Values->incomingValue[Index].value;
}

static BOOLEAN TitanPacketAddress(const FWPS_INCOMING_VALUES0 *Values, UINT16 Index, UINT16 Family, UCHAR Address[16])
{
    if (Family == 6) {
        const FWP_VALUE0 *field = TitanPacketField(Values, Index, FWP_BYTE_ARRAY16_TYPE);
        if (field == NULL || field->byteArray16 == NULL) {
            return FALSE;
        }
        RtlCopyMemory(Address, field->byteArray16->byteArray16, 16);
    } else {
        const FWP_VALUE0 *field = TitanPacketField(Values, Index, FWP_UINT32);
        if (field == NULL) {
            return FALSE;
        }
        Address[0] = (UCHAR)(field->uint32 >> 24);
        Address[1] = (UCHAR)(field->uint32 >> 16);
        Address[2] = (UCHAR)(field->uint32 >> 8);
        Address[3] = (UCHAR)field->uint32;
    }
    return TRUE;
}

static ULONG TitanNetworkBytes(_In_opt_ NET_BUFFER_LIST *List)
{
    ULONG bytes = 0;
    while (List != NULL) {
        NET_BUFFER *buffer = NET_BUFFER_LIST_FIRST_NB(List);
        while (buffer != NULL) {
            bytes += NET_BUFFER_DATA_LENGTH(buffer);
            buffer = NET_BUFFER_NEXT_NB(buffer);
        }
        List = NET_BUFFER_LIST_NEXT_NBL(List);
    }
    return bytes;
}

static VOID TitanNetworkRemove(_In_ ULONG Pid)
{
    if (Pid == 0) {
        return;
    }
    ULONG index = (Pid * 2654435761u) & (TITAN_NETWORK_SLOTS - 1u);
    for (ULONG probe = 0; probe < 8; ++probe) {
        TITAN_NETWORK_COUNTER *counter = &TitanNetworkCounters[index];
        if (ReadNoFence64(&counter->Pid) == (LONG64)Pid) {
            InterlockedExchange64(&counter->Pid, 0);
            InterlockedExchange64(&counter->Incoming, 0);
            InterlockedExchange64(&counter->Outgoing, 0);
            return;
        }
        index = (index + 1u) & (TITAN_NETWORK_SLOTS - 1u);
    }
}

static VOID TitanNetworkAdd(_In_ ULONG Pid, _In_ ULONG Bytes, _In_ BOOLEAN Inbound)
{
    if (Pid == 0 || Bytes == 0) {
        return;
    }
    ULONG index = (Pid * 2654435761u) & (TITAN_NETWORK_SLOTS - 1u);
    for (ULONG probe = 0; probe < 8; ++probe) {
        TITAN_NETWORK_COUNTER *counter = &TitanNetworkCounters[index];
        LONG64 current = ReadNoFence64(&counter->Pid);
        if (current == (LONG64)Pid) {
            break;
        }
        if (current == 0 && InterlockedCompareExchange64(&counter->Pid, (LONG64)Pid, 0) == 0) {
            break;
        }
        index = (index + 1u) & (TITAN_NETWORK_SLOTS - 1u);
    }
    TITAN_NETWORK_COUNTER *counter = &TitanNetworkCounters[index];
    if (ReadNoFence64(&counter->Pid) != (LONG64)Pid) {
        return;
    }
    if (Inbound) {
        InterlockedExchangeAdd64(&counter->Incoming, (LONG64)Bytes);
    } else {
        InterlockedExchangeAdd64(&counter->Outgoing, (LONG64)Bytes);
    }
}

static VOID TitanNetworkIndication(_In_ const FWPS_INCOMING_VALUES0 *Values,
                                  _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
                                  _In_opt_ NET_BUFFER_LIST *LayerData)
{
    if (LayerData == NULL || Values == NULL || Metadata == NULL ||
        !FWPS_IS_METADATA_FIELD_PRESENT(Metadata, FWPS_METADATA_FIELD_PROCESS_ID)) {
        return;
    }
    const TITAN_PACKET_LAYER *layout = NULL;
    for (ULONG i = 0; i < RTL_NUMBER_OF(TitanPacketLayers); ++i) {
        if (Values->layerId == TitanPacketLayers[i].LayerId) {
            layout = &TitanPacketLayers[i];
            break;
        }
    }
    if (layout == NULL || layout->Direction == MAXUSHORT) {
        return;
    }
    const FWP_VALUE0 *direction = TitanPacketField(Values, layout->Direction, FWP_UINT32);
    if (direction == NULL ||
        (direction->uint32 != FWP_DIRECTION_INBOUND && direction->uint32 != FWP_DIRECTION_OUTBOUND)) {
        return;
    }
    TitanNetworkAdd((ULONG)Metadata->processId, TitanNetworkBytes(LayerData),
                    direction->uint32 == FWP_DIRECTION_INBOUND);
}

NTSTATUS TitanNetworkSnapshot(_Out_ TITAN_DRIVER_NETWORK_SNAPSHOT *Header,
                             _In_ ULONG OutputSize, _Out_ ULONG_PTR *Written)
{
    if (OutputSize < sizeof(*Header)) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    const ULONG capacity = (OutputSize - sizeof(*Header)) / sizeof(TITAN_DRIVER_NETWORK);
    if (capacity == 0) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    TITAN_DRIVER_NETWORK *records = (TITAN_DRIVER_NETWORK *)(Header + 1);
    ULONG count = 0;
    for (ULONG index = 0; index < TITAN_NETWORK_SLOTS && count < capacity; ++index) {
        const LONG64 pid = ReadNoFence64(&TitanNetworkCounters[index].Pid);
        if (pid <= 0) {
            continue;
        }
        records[count].pid = (UINT64)pid;
        records[count].incoming = (UINT64)ReadNoFence64(&TitanNetworkCounters[index].Incoming);
        records[count].outgoing = (UINT64)ReadNoFence64(&TitanNetworkCounters[index].Outgoing);
        ++count;
    }

    LARGE_INTEGER frequency;
    const LARGE_INTEGER now = KeQueryPerformanceCounter(&frequency);
    RtlZeroMemory(Header, sizeof(*Header));
    Header->version = TITAN_DRIVER_VERSION;
    Header->size = sizeof(*Header);
    Header->count = count;
    Header->entry_size = sizeof(TITAN_DRIVER_NETWORK);
    Header->qpc_frequency = (UINT64)frequency.QuadPart;
    Header->qpc_now = (UINT64)now.QuadPart;
    *Written = sizeof(*Header) + count * sizeof(TITAN_DRIVER_NETWORK);
    return STATUS_SUCCESS;
}

static BOOLEAN TitanPacketTuple(const FWPS_INCOMING_VALUES0 *Values, const TITAN_PACKET_LAYER *Layout,
                               TITAN_PACKET_TUPLE *Tuple)
{
    const FWP_VALUE0 *local = TitanPacketField(Values, Layout->LocalPort, FWP_UINT16);
    const FWP_VALUE0 *remote = TitanPacketField(Values, Layout->RemotePort, FWP_UINT16);
    if (local == NULL || remote == NULL) {
        return FALSE;
    }
    Tuple->Family = Layout->Family;
    Tuple->Protocol = Layout->Protocol;
    if (Layout->ProtocolField != MAXUSHORT) {
        const FWP_VALUE0 *protocol = TitanPacketField(Values, Layout->ProtocolField, FWP_UINT8);
        if (protocol == NULL || (protocol->uint8 != 6 && protocol->uint8 != 17) ||
            (Layout->Protocol != 0 && Layout->Protocol != protocol->uint8)) {
            return FALSE;
        }
        Tuple->Protocol = protocol->uint8;
    }
    Tuple->LocalPort = local->uint16;
    Tuple->RemotePort = remote->uint16;
    return TitanPacketAddress(Values, Layout->LocalAddress, Layout->Family, Tuple->Local) &&
           TitanPacketAddress(Values, Layout->RemoteAddress, Layout->Family, Tuple->Remote);
}

static ULONG TitanPacketBucket(UINT64 Endpoint)
{
    UINT64 hash = Endpoint ^ (Endpoint >> 17) ^ (Endpoint >> 37);
    return (ULONG)hash & (TITAN_PACKET_BUCKETS - 1);
}

static VOID TitanPacketRemember(ULONG Bucket, UINT64 Flow, UINT64 Endpoint, UINT64 Epoch, ULONG Generation,
                                const TITAN_PACKET_TUPLE *Tuple, BOOLEAN Selected)
{
    TITAN_PACKET_FLOW *bucket = Packets.Flows[Bucket];
    TITAN_PACKET_FLOW *available = NULL;
    for (ULONG i = 0; i < TITAN_PACKET_WAYS; ++i) {
        TITAN_PACKET_FLOW *entry = &bucket[i];
        if (entry->Generation != Generation || entry->MapEpoch != Epoch) {
            available = entry;
        } else if (entry->Handle == Flow && entry->Endpoint == Endpoint) {
            if (!Selected) {
                entry->Generation = 0;
                return;
            }
            available = entry;
            break;
        }
    }
    if (Selected) {
        if (available == NULL) {
            InterlockedIncrement64(&Packets.Drops);
            return;
        }
        available->Handle = Flow;
        available->Endpoint = Endpoint;
        available->MapEpoch = Epoch;
        available->Generation = Generation;
        available->Tuple = *Tuple;
    }
}

static BOOLEAN TitanPacketKnown(ULONG Bucket, UINT64 Flow, UINT64 Endpoint, UINT64 Epoch, ULONG Generation,
                                const TITAN_PACKET_TUPLE *Tuple)
{
    const TITAN_PACKET_FLOW *bucket = Packets.Flows[Bucket];
    for (ULONG i = 0; i < TITAN_PACKET_WAYS; ++i) {
        const TITAN_PACKET_FLOW *entry = &bucket[i];
        if (entry->Generation == Generation && entry->MapEpoch == Epoch &&
            entry->Handle == Flow && entry->Endpoint == Endpoint &&
            RtlCompareMemory(&entry->Tuple, Tuple, sizeof(*Tuple)) == sizeof(*Tuple)) {
            return TRUE;
        }
    }
    return FALSE;
}

static VOID TitanPacketResetQueue(ULONG Generation)
{
    if (Packets.QueueGeneration != Generation) {
        Packets.QueueGeneration = Generation;
        Packets.Head = 0;
        Packets.Used = 0;
        Packets.Sequence = 0;
    }
}

static VOID TitanPacketRecord(UINT64 Active, const TITAN_PACKET_TUPLE *Tuple, BOOLEAN Inbound,
                              BOOLEAN TransportHeader, NET_BUFFER *Buffer)
{
    ULONG indicated = NET_BUFFER_DATA_LENGTH(Buffer);
    if (indicated == 0) {
        return;
    }
    TitanPacketResetQueue((ULONG)(Active >> 32));
    if (Packets.Used == TITAN_PACKET_SLOTS) {
        InterlockedIncrement64(&Packets.Drops);
        return;
    }
    TITAN_PACKET_RECORD *record = &Packets.Ring[(Packets.Head + Packets.Used) % TITAN_PACKET_SLOTS];
    RtlZeroMemory(record, sizeof(*record));
    record->qpc = (UINT64)KeQueryPerformanceCounter(NULL).QuadPart;
    record->sequence = ++Packets.Sequence;
    record->pid = (ULONG)Active;
    record->flags = (Inbound ? TITAN_PACKET_INBOUND : 0u) |
                    (TransportHeader ? TITAN_PACKET_TRANSPORT_HEADER : 0u);
    record->indicated = indicated;
    record->captured = min(indicated, (ULONG)ReadAcquire(&Packets.SnapLength));
    record->local_port = Tuple->LocalPort;
    record->remote_port = Tuple->RemotePort;
    record->family = Tuple->Family;
    record->protocol = Tuple->Protocol;
    RtlCopyMemory(record->local_address, Tuple->Local, sizeof(record->local_address));
    RtlCopyMemory(record->remote_address, Tuple->Remote, sizeof(record->remote_address));
    if (record->captured != 0) {
        const VOID *data = NdisGetDataBuffer(Buffer, record->captured, record->bytes, 1, 0);
        if (data == NULL) {
            RtlZeroMemory(record->bytes, sizeof(record->bytes));
            record->flags |= TITAN_PACKET_COPY_FAILED;
            record->captured = 0;
        } else if (data != record->bytes) {
            RtlCopyMemory(record->bytes, data, record->captured);
        }
    }
    ++Packets.Used;
}

static BOOLEAN TitanPacketRetreatTcp(NET_BUFFER *Buffer, ULONG HeaderSize, const TITAN_PACKET_TUPLE *Tuple)
{
    if (HeaderSize < 20u || HeaderSize > 60u || HeaderSize % 4u != 0 ||
        NET_BUFFER_DATA_OFFSET(Buffer) < HeaderSize ||
        NdisRetreatNetBufferDataStart(Buffer, HeaderSize, 0, NULL) != NDIS_STATUS_SUCCESS) {
        return FALSE;
    }

    UCHAR storage[20];
    const UCHAR *header = NdisGetDataBuffer(Buffer, sizeof(storage), storage, 1, 0);
    if (header != NULL && (ULONG)(header[12] >> 4) * 4u == HeaderSize &&
        ((header[0] << 8) | header[1]) == Tuple->RemotePort &&
        ((header[2] << 8) | header[3]) == Tuple->LocalPort) {
        return TRUE;
    }
    NdisAdvanceNetBufferDataStart(Buffer, HeaderSize, FALSE, NULL);
    return FALSE;
}

static VOID TitanPacketCaptureList(UINT64 Active, const TITAN_PACKET_TUPLE *Tuple, BOOLEAN Inbound,
                                   ULONG HeaderSize, NET_BUFFER_LIST *List)
{
    ULONG count = 0;
    while (List != NULL) {
        NET_BUFFER *buffer = NET_BUFFER_LIST_FIRST_NB(List);
        do {
            if (count == TITAN_PACKET_INDICATION_LIMIT) {
                InterlockedIncrement64(&Packets.Drops);
                return;
            }
            if (buffer != NULL) {
                // Inbound stream packet data starts after the TCP header. Restore the
                // original indication offset before returning control to WFP.
                const BOOLEAN retreated = buffer == NET_BUFFER_LIST_FIRST_NB(List) &&
                    TitanPacketRetreatTcp(buffer, HeaderSize, Tuple);
                TitanPacketRecord(Active, Tuple, Inbound, !Inbound || retreated, buffer);
                if (retreated) {
                    NdisAdvanceNetBufferDataStart(buffer, HeaderSize, FALSE, NULL);
                }
                buffer = NET_BUFFER_NEXT_NB(buffer);
            }
            ++count;
        } while (buffer != NULL);
        List = NET_BUFFER_LIST_NEXT_NBL(List);
    }
}

static VOID TitanPacketInspect(const FWPS_INCOMING_VALUES0 *Values, const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
                               VOID *LayerData, UINT64 Active)
{
    ULONG generation = (ULONG)(Active >> 32);
    if (!FWPS_IS_METADATA_FIELD_PRESENT(Metadata, FWPS_METADATA_FIELD_TRANSPORT_ENDPOINT_HANDLE) ||
        Metadata->transportEndpointHandle == 0) {
        return;
    }
    const UINT64 endpoint = Metadata->transportEndpointHandle;
    const ULONG bucketIndex = TitanPacketBucket(endpoint);
    volatile LONG *gate = &Packets.MapGates[bucketIndex];
    volatile LONG64 *bucketEpoch = &Packets.MapEpochs[bucketIndex];
    const UINT64 epoch = (UINT64)ReadAcquire64(bucketEpoch);
    if (Values->layerId == FWPS_LAYER_ALE_ENDPOINT_CLOSURE_V4 ||
        Values->layerId == FWPS_LAYER_ALE_ENDPOINT_CLOSURE_V6) {
        if (!TitanTryGate(gate)) {
            InterlockedIncrement64(bucketEpoch);
            InterlockedIncrement64(&Packets.Drops);
            return;
        }
        TITAN_PACKET_FLOW *bucket = Packets.Flows[bucketIndex];
        for (ULONG i = 0; i < TITAN_PACKET_WAYS; ++i) {
            if (bucket[i].Endpoint == endpoint) {
                bucket[i].Generation = 0;
            }
        }
        TitanReleaseGate(gate);
        return;
    }
    if (!FWPS_IS_METADATA_FIELD_PRESENT(Metadata, FWPS_METADATA_FIELD_FLOW_HANDLE) || Metadata->flowHandle == 0) {
        return;
    }
    const TITAN_PACKET_LAYER *layout = NULL;
    for (ULONG i = 0; i < RTL_NUMBER_OF(TitanPacketLayers); ++i) {
        if (Values->layerId == TitanPacketLayers[i].LayerId) {
            layout = &TitanPacketLayers[i];
            break;
        }
    }
    if (layout == NULL) {
        return;
    }
    const BOOLEAN flowEstablished = layout->Direction == MAXUSHORT;
    const BOOLEAN targetPacket =
        FWPS_IS_METADATA_FIELD_PRESENT(Metadata, FWPS_METADATA_FIELD_PROCESS_ID) &&
        Metadata->processId == (ULONG)Active;
    const BOOLEAN selected = flowEstablished && targetPacket;
    TITAN_PACKET_TUPLE tuple = {0};
    if ((!flowEstablished || selected) && !TitanPacketTuple(Values, layout, &tuple)) {
        return;
    }
    const FWP_VALUE0 *direction = flowEstablished ? NULL : TitanPacketField(Values, layout->Direction, FWP_UINT32);
    if (!flowEstablished && (LayerData == NULL || direction == NULL ||
        (direction->uint32 != FWP_DIRECTION_INBOUND && direction->uint32 != FWP_DIRECTION_OUTBOUND))) {
        return;
    }
    if (!TitanTryGate(gate)) {
        if (flowEstablished) {
            InterlockedIncrement64(bucketEpoch);
        }
        InterlockedIncrement64(&Packets.Drops);
        return;
    }
    BOOLEAN known = FALSE;
    if ((UINT64)ReadAcquire64(&Packets.ActiveTarget) == Active && (UINT64)ReadAcquire64(bucketEpoch) == epoch) {
        if (flowEstablished) {
            TitanPacketRemember(bucketIndex, Metadata->flowHandle, endpoint, epoch, generation, &tuple, selected);
        } else {
            known = TitanPacketKnown(bucketIndex, Metadata->flowHandle, endpoint, epoch, generation, &tuple);
        }
    }
    TitanReleaseGate(gate);
    // Capture data on connections that existed before capture started. The
    // flow table only learns flows from ALE_FLOW_ESTABLISHED indications.
    if (!known && targetPacket && !flowEstablished) {
        known = TRUE;
    }
    if (!known) {
        return;
    }
    if (!TitanTryGate(&Packets.QueueGate)) {
        InterlockedIncrement64(&Packets.Drops);
        return;
    }
    if ((UINT64)ReadAcquire64(&Packets.ActiveTarget) == Active && (UINT64)ReadAcquire64(bucketEpoch) == epoch) {
        const BOOLEAN inbound = direction->uint32 == FWP_DIRECTION_INBOUND;
        const ULONG headerSize = inbound && tuple.Protocol == 6 &&
            FWPS_IS_METADATA_FIELD_PRESENT(Metadata, FWPS_METADATA_FIELD_TRANSPORT_HEADER_SIZE)
            ? Metadata->transportHeaderSize : 0;
        TitanPacketCaptureList(Active, &tuple, inbound, headerSize, LayerData);
    }
    TitanReleaseGate(&Packets.QueueGate);
}

static VOID NTAPI TitanPacketClassify(const FWPS_INCOMING_VALUES0 *Values,
    const FWPS_INCOMING_METADATA_VALUES0 *Metadata, VOID *LayerData, const FWPS_FILTER0 *Filter,
    UINT64 FlowContext, FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);
    if ((ClassifyOut->rights & FWPS_RIGHT_ACTION_WRITE) != 0) {
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
    }
    if (Values != NULL && Metadata != NULL && ExAcquireRundownProtection(&Titan.Rundown)) {
        const UINT64 active = (UINT64)ReadAcquire64(&Packets.ActiveTarget);
        if ((ULONG)active != 0) {
            TitanPacketInspect(Values, Metadata, LayerData, active);
        }
        TitanNetworkIndication(Values, Metadata, (NET_BUFFER_LIST *)LayerData);
        ExReleaseRundownProtection(&Titan.Rundown);
    }
}

static NTSTATUS NTAPI TitanPacketNotify(FWPS_CALLOUT_NOTIFY_TYPE Type, const GUID *FilterKey, FWPS_FILTER0 *Filter)
{
    UNREFERENCED_PARAMETER(Type);
    UNREFERENCED_PARAMETER(FilterKey);
    UNREFERENCED_PARAMETER(Filter);
    return STATUS_SUCCESS;
}

static NTSTATUS TitanPacketAddCallout(TITAN_PACKET_CALLOUT *Entry)
{
    FWPS_CALLOUT0 runtime = {0};
    runtime.calloutKey = Entry->Key;
    runtime.flags = FWP_CALLOUT_FLAG_ALLOW_OFFLOAD;
    runtime.classifyFn = TitanPacketClassify;
    runtime.notifyFn = TitanPacketNotify;
    NTSTATUS status = FwpsCalloutRegister0(Packets.Device, &runtime, &Entry->RuntimeId);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    FWPM_CALLOUT0 callout = {0};
    callout.calloutKey = Entry->Key;
    callout.displayData.name = L"TITAN packet observation";
    callout.applicableLayer = *Entry->Layer;
    status = FwpmCalloutAdd0(Packets.Engine, &callout, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    FWPM_FILTER0 filter = {0};
    filter.displayData.name = L"TITAN packet observation";
    filter.layerKey = *Entry->Layer;
    filter.subLayerKey = TitanPacketSublayer;
    filter.weight.type = FWP_EMPTY;
    filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    filter.action.calloutKey = Entry->Key;
    return FwpmFilterAdd0(Packets.Engine, &filter, NULL, NULL);
}

static VOID TitanPacketRemoveWfp(VOID)
{
    if (Packets.Engine != NULL) {
        (VOID)FwpmEngineClose0(Packets.Engine);
        Packets.Engine = NULL;
    }
    for (ULONG i = 0; i < RTL_NUMBER_OF(TitanPacketCallouts); ++i) {
        if (TitanPacketCallouts[i].RuntimeId != 0) {
            LARGE_INTEGER interval;
            interval.QuadPart = -100000; /* Retry teardown at PASSIVE_LEVEL, without spinning. */
            for (;;) {
                NTSTATUS status = FwpsCalloutUnregisterById0(TitanPacketCallouts[i].RuntimeId);
                if (NT_SUCCESS(status) || status == STATUS_FWP_CALLOUT_NOT_FOUND) {
                    break;
                }
                status = FwpsCalloutUnregisterByKey0(&TitanPacketCallouts[i].Key);
                if (NT_SUCCESS(status) || status == STATUS_FWP_CALLOUT_NOT_FOUND) {
                    break;
                }
                (VOID)KeDelayExecutionThread(KernelMode, FALSE, &interval);
            }
            TitanPacketCallouts[i].RuntimeId = 0;
        }
    }
}

static NTSTATUS TitanPacketRegisterWfp(VOID)
{
    FWPM_SESSION0 session = {0};
    session.displayData.name = L"TITAN live packet observation";
    session.flags = FWPM_SESSION_FLAG_DYNAMIC;
    session.txnWaitTimeoutInMSec = 1000;
    NTSTATUS status = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &session, &Packets.Engine);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = FwpmTransactionBegin0(Packets.Engine, 0);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    FWPM_SUBLAYER0 sublayer = {0};
    sublayer.subLayerKey = TitanPacketSublayer;
    sublayer.displayData.name = L"TITAN passive packet observation";
    sublayer.weight = 0x100;
    status = FwpmSubLayerAdd0(Packets.Engine, &sublayer, NULL);
    for (ULONG i = 0; NT_SUCCESS(status) && i < RTL_NUMBER_OF(TitanPacketCallouts); ++i) {
        status = TitanPacketAddCallout(&TitanPacketCallouts[i]);
    }
    if (NT_SUCCESS(status)) {
        status = FwpmTransactionCommit0(Packets.Engine);
    }
    if (!NT_SUCCESS(status)) {
        (VOID)FwpmTransactionAbort0(Packets.Engine);
    }
    return status;
}

static VOID TitanPacketStopTarget(VOID)
{
    InterlockedExchange64(&Packets.ActiveTarget, 0);
    if (Packets.Target != NULL) {
        ObDereferenceObject(Packets.Target);
        Packets.Target = NULL;
    }
}

static NTSTATUS TitanPacketConfigure(const TITAN_PACKET_CONFIG *Config)
{
    if (Config->version != TITAN_PACKET_VERSION) {
        return STATUS_REVISION_MISMATCH;
    }
    if (Config->size != sizeof(*Config)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Config->pid == 0) {
        if (Config->creation != 0 || Config->snaplen != 0) {
            return STATUS_INVALID_PARAMETER;
        }
        TitanPacketStopTarget();
        return STATUS_SUCCESS;
    }
    if (Config->pid <= 4 || Config->creation == 0 || Config->snaplen == 0 || Config->snaplen > TITAN_PACKET_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!NT_SUCCESS(Packets.Status)) {
        return STATUS_DEVICE_NOT_READY;
    }
    PEPROCESS process;
    NTSTATUS status = PsLookupProcessByProcessId(ULongToHandle(Config->pid), &process);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((UINT64)PsGetProcessCreateTimeQuadPart(process) != Config->creation ||
        PsGetProcessExitStatus(process) != STATUS_PENDING) {
        ObDereferenceObject(process);
        return STATUS_PROCESS_IS_TERMINATING;
    }
    TitanPacketStopTarget();
    ++Packets.Generation;
    if (Packets.Generation == 0) {
        Packets.Generation = 1;
    }
    Packets.Target = process;
    Packets.DropBase = (UINT64)ReadAcquire64(&Packets.Drops);
    InterlockedExchange(&Packets.SnapLength, (LONG)Config->snaplen);
    InterlockedExchange64(&Packets.TargetCreation, (LONG64)Config->creation);
    InterlockedExchange64(&Packets.ActiveTarget, (LONG64)(((UINT64)Packets.Generation << 32) | Config->pid));
    if (PsGetProcessExitStatus(process) != STATUS_PENDING) {
        TitanPacketStopTarget();
        return STATUS_PROCESS_IS_TERMINATING;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS TitanPacketReadBatch(TITAN_PACKET_BATCH *Batch, ULONG Maximum, ULONG_PTR *Written)
{
    UINT64 active = (UINT64)ReadAcquire64(&Packets.ActiveTarget);
    if ((ULONG)active == 0) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    ULONG count = 0;
    if (TitanTryGate(&Packets.QueueGate)) {
        TitanPacketResetQueue((ULONG)(active >> 32));
        count = min(Maximum, Packets.Used);
        TITAN_PACKET_RECORD *output = (TITAN_PACKET_RECORD *)(Batch + 1);
        for (ULONG i = 0; i < count; ++i) {
            output[i] = Packets.Ring[Packets.Head];
            RtlSecureZeroMemory(&Packets.Ring[Packets.Head], sizeof(Packets.Ring[Packets.Head]));
            Packets.Head = (Packets.Head + 1) % TITAN_PACKET_SLOTS;
        }
        Packets.Used -= count;
        TitanReleaseGate(&Packets.QueueGate);
    }

    RtlZeroMemory(Batch, sizeof(*Batch));
    Batch->version = TITAN_PACKET_VERSION;
    Batch->size = sizeof(*Batch);
    Batch->count = count;
    Batch->event_size = sizeof(TITAN_PACKET_RECORD);
    Batch->dropped = (UINT64)ReadAcquire64(&Packets.Drops) - Packets.DropBase;
    Batch->qpc_frequency = (UINT64)Titan.QpcFrequency.QuadPart;
    *Written = sizeof(*Batch) + (SIZE_T)count * sizeof(TITAN_PACKET_RECORD);
    return STATUS_SUCCESS;
}

static NTSTATUS TitanPacketControl(PIRP Irp, PIO_STACK_LOCATION Stack, ULONG_PTR *Written)
{
    NTSTATUS status = IoValidateDeviceIoControlAccess(Irp, FILE_READ_DATA | FILE_WRITE_DATA);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    const ULONG input = Stack->Parameters.DeviceIoControl.InputBufferLength;
    const ULONG output = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buffer = Irp->AssociatedIrp.SystemBuffer;
    if (buffer == NULL) {
        return STATUS_INFO_LENGTH_MISMATCH;
    }
    switch (Stack->Parameters.DeviceIoControl.IoControlCode) {
    case TITAN_IOCTL_PACKET_CONFIG:
        if (input != sizeof(TITAN_PACKET_CONFIG) || output != 0) {
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        return TitanPacketConfigure(buffer);
    case TITAN_IOCTL_PACKET_READ: {
        if (input != sizeof(TITAN_DRIVER_REQUEST)) {
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        const TITAN_DRIVER_REQUEST request = *(const TITAN_DRIVER_REQUEST *)buffer;
        if (request.version != TITAN_PACKET_VERSION) {
            return STATUS_REVISION_MISMATCH;
        }
        if (request.size != sizeof(request) || request.reserved != 0 || request.arg == 0 ||
            request.arg > TITAN_PACKET_MAX_BATCH) {
            return STATUS_INVALID_PARAMETER;
        }
        if (output < sizeof(TITAN_PACKET_BATCH) + (SIZE_T)request.arg * sizeof(TITAN_PACKET_RECORD)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        return TitanPacketReadBatch(buffer, request.arg, Written);
    }
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

BOOLEAN TitanIsPacketDevice(PDEVICE_OBJECT Device)
{
    return Device == Packets.Device;
}

NTSTATUS TitanPacketDispatch(PIRP Irp, PIO_STACK_LOCATION Stack, ULONG_PTR *Written)
{
    if (KeGetCurrentIrql() > APC_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    PFILE_OBJECT file = Stack->FileObject;
    if (Stack->MajorFunction == IRP_MJ_CLOSE) {
        return STATUS_SUCCESS;
    }
    ExAcquireFastMutex(&Packets.Control);
    switch (Stack->MajorFunction) {
    case IRP_MJ_CREATE:
        if (file == NULL || file->FileName.Length != 0 || file->RelatedFileObject != NULL) {
            status = STATUS_OBJECT_NAME_NOT_FOUND;
        } else if (ReadAcquire(&Titan.Closing) != 0) {
            status = STATUS_DELETE_PENDING;
        } else if (Packets.Owner != NULL) {
            status = STATUS_SHARING_VIOLATION;
        } else {
            Packets.Owner = file;
            *Written = FILE_OPENED;
            status = STATUS_SUCCESS;
        }
        break;
    case IRP_MJ_CLEANUP:
        if (Packets.Owner == file) {
            TitanPacketStopTarget();
            Packets.Owner = NULL;
        }
        status = STATUS_SUCCESS;
        break;
    case IRP_MJ_DEVICE_CONTROL:
        if (ReadAcquire(&Titan.Closing) != 0) {
            status = STATUS_DELETE_PENDING;
        } else if (file == NULL || Packets.Owner != file) {
            status = STATUS_FILE_CLOSED;
        } else {
            status = TitanPacketControl(Irp, Stack, Written);
        }
        break;
    }
    ExReleaseFastMutex(&Packets.Control);
    return status;
}

VOID TitanPacketProcessExit(PEPROCESS Process, HANDLE ProcessId)
{
    TitanNetworkRemove(HandleToULong(ProcessId));
    UINT64 active = (UINT64)ReadAcquire64(&Packets.ActiveTarget);
    if ((ULONG)active != 0 && (UINT64)(ULONG_PTR)ProcessId == (ULONG)active &&
        PsGetProcessCreateTimeQuadPart(Process) == ReadAcquire64(&Packets.TargetCreation)) {
        (VOID)InterlockedCompareExchange64(&Packets.ActiveTarget, 0, (LONG64)active);
    }
}

NTSTATUS TitanPacketInitialize(PDRIVER_OBJECT Driver)
{
    ExInitializeFastMutex(&Packets.Control);
    NTSTATUS status = IoCreateDeviceSecure(Driver, 0, (PUNICODE_STRING)&TitanPacketDeviceName,
        TITAN_DRIVER_DEVICE_TYPE, FILE_DEVICE_SECURE_OPEN, TRUE, &SDDL_DEVOBJ_SYS_ALL,
        &TitanPacketSecurityClass, &Packets.Device);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = IoCreateSymbolicLink((PUNICODE_STRING)&TitanPacketLinkName, (PUNICODE_STRING)&TitanPacketDeviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(Packets.Device);
        Packets.Device = NULL;
        return status;
    }
    Packets.Linked = TRUE;
    Packets.Status = (Titan.Available & TITAN_MASK_PROCESS) != 0 ? TitanPacketRegisterWfp() : STATUS_NOT_SUPPORTED;
    if (!NT_SUCCESS(Packets.Status)) {
        TitanPacketRemoveWfp();
    }
    Packets.Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return Packets.Status;
}

VOID TitanPacketDetach(VOID)
{
    if (Packets.Device == NULL) {
        return;
    }
    if (Packets.Linked) {
        IoDeleteSymbolicLink((PUNICODE_STRING)&TitanPacketLinkName);
        Packets.Linked = FALSE;
    }
    ExAcquireFastMutex(&Packets.Control);
    TitanPacketStopTarget();
    ExReleaseFastMutex(&Packets.Control);
    TitanPacketRemoveWfp();
}

VOID TitanPacketDeleteDevice(VOID)
{
    if (Packets.Device != NULL) {
        IoDeleteDevice(Packets.Device);
        Packets.Device = NULL;
    }
    RtlSecureZeroMemory(Packets.Ring, sizeof(Packets.Ring));
}
