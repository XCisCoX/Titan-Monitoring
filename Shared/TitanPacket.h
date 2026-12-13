#ifndef TITAN_PACKET_PROTOCOL_H
#define TITAN_PACKET_PROTOCOL_H

#include "TitanDriver.h"

#define TITAN_PACKET_DEVICE_PATH L"\\\\.\\TitanPackets"
#define TITAN_PACKET_PIPE_PREFIX L"\\\\.\\pipe\\TITAN-WfpPackets-v1-"
#define TITAN_PACKET_VERSION 1u
#define TITAN_PACKET_BYTES 4096u
#define TITAN_PACKET_MAX_BATCH 8u
#define TITAN_PACKET_MIN_DURATION_MS 5000u
#define TITAN_PACKET_MAX_DURATION_MS 120000u

#define TITAN_IOCTL_PACKET_CONFIG TITAN_DRIVER_CTL(0x810u)
#define TITAN_IOCTL_PACKET_READ TITAN_DRIVER_CTL(0x811u)

enum {
    TITAN_PACKET_INBOUND = 1u << 0u,
    TITAN_PACKET_TRANSPORT_HEADER = 1u << 1u,
    TITAN_PACKET_COPY_FAILED = 1u << 2u,
    TITAN_PACKET_KNOWN_FLAGS = TITAN_PACKET_INBOUND | TITAN_PACKET_TRANSPORT_HEADER | TITAN_PACKET_COPY_FAILED
};

typedef struct TITAN_PACKET_CONFIG {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 pid;
    TITAN_UINT32 snaplen;
    TITAN_UINT64 creation;
} TITAN_PACKET_CONFIG;

typedef struct TITAN_PACKET_RECORD {
    TITAN_UINT64 qpc;
    TITAN_UINT64 sequence;
    TITAN_UINT32 pid;
    TITAN_UINT32 flags;
    TITAN_UINT32 indicated;
    TITAN_UINT32 captured;
    TITAN_UINT16 local_port;
    TITAN_UINT16 remote_port;
    TITAN_UINT16 family;
    TITAN_UINT16 protocol;
    unsigned char local_address[16];
    unsigned char remote_address[16];
    unsigned char bytes[TITAN_PACKET_BYTES];
} TITAN_PACKET_RECORD;

typedef struct TITAN_PACKET_BATCH {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 count;
    TITAN_UINT32 event_size;
    TITAN_UINT64 dropped;
    TITAN_UINT64 qpc_frequency;
} TITAN_PACKET_BATCH;

typedef struct TITAN_PACKET_REQUEST {
    TITAN_PACKET_CONFIG target;
    TITAN_UINT32 duration_ms;
    TITAN_UINT32 reserved;
} TITAN_PACKET_REQUEST;

typedef struct TITAN_PACKET_MESSAGE {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 status;
    TITAN_UINT32 finished;
    TITAN_PACKET_BATCH batch;
    TITAN_UINT64 qpc_origin;
} TITAN_PACKET_MESSAGE;

#if defined(__cplusplus)
#define TITAN_PACKET_ASSERT static_assert
#else
#define TITAN_PACKET_ASSERT_CAT_(a, b) a##b
#define TITAN_PACKET_ASSERT_CAT(a, b) TITAN_PACKET_ASSERT_CAT_(a, b)
#define TITAN_PACKET_ASSERT(cond, msg) \
    typedef char TITAN_PACKET_ASSERT_CAT(titan_packet_abi_assert_, __LINE__)[(cond) ? 1 : -1]
#endif

TITAN_PACKET_ASSERT(sizeof(TITAN_PACKET_CONFIG) == 24, "TITAN packet config ABI");
TITAN_PACKET_ASSERT(sizeof(TITAN_PACKET_RECORD) == 4168, "TITAN packet record ABI");
TITAN_PACKET_ASSERT(offsetof(TITAN_PACKET_RECORD, bytes) == 72, "TITAN packet bytes ABI");
TITAN_PACKET_ASSERT(sizeof(TITAN_PACKET_BATCH) == 32, "TITAN packet batch ABI");
TITAN_PACKET_ASSERT(sizeof(TITAN_PACKET_REQUEST) == 32, "TITAN packet request ABI");
TITAN_PACKET_ASSERT(sizeof(TITAN_PACKET_MESSAGE) == 56, "TITAN packet message ABI");

#undef TITAN_PACKET_ASSERT
#endif
