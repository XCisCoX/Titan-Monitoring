#ifndef TITAN_DRIVER_PROTOCOL_H
#define TITAN_DRIVER_PROTOCOL_H

#include <stddef.h>
#if defined(TITAN_DRIVER_KERNEL_TYPES)
typedef UINT16 TITAN_UINT16;
typedef UINT32 TITAN_UINT32;
typedef UINT64 TITAN_UINT64;
typedef INT32 TITAN_INT32;
#else
#include <stdint.h>
typedef uint16_t TITAN_UINT16;
typedef uint32_t TITAN_UINT32;
typedef uint64_t TITAN_UINT64;
typedef int32_t TITAN_INT32;
#endif

#define TITAN_DRIVER_DEVICE_PATH L"\\\\.\\TitanMonitor"
#define TITAN_DRIVER_VERSION 1u
#define TITAN_DRIVER_MAX_BATCH 128u
#define TITAN_DRIVER_NAME_CHARS 256u
#define TITAN_DRIVER_MODULE_LIMIT 2048u
#define TITAN_DRIVER_MODULE_PATH 256u

/* CTL_CODE with a vendor device type, METHOD_BUFFERED and both access bits. */
#define TITAN_DRIVER_DEVICE_TYPE 0x8005u
#define TITAN_DRIVER_CTL(function) ((TITAN_DRIVER_DEVICE_TYPE << 16u) | (3u << 14u) | ((function) << 2u))
#define TITAN_IOCTL_QUERY TITAN_DRIVER_CTL(0x800u)
#define TITAN_IOCTL_CONFIGURE TITAN_DRIVER_CTL(0x801u)
#define TITAN_IOCTL_READ TITAN_DRIVER_CTL(0x802u)
#define TITAN_IOCTL_TIMING TITAN_DRIVER_CTL(0x803u)
#define TITAN_IOCTL_MODULES TITAN_DRIVER_CTL(0x804u)

enum {
    TITAN_MASK_PROCESS = 1u << 0u,
    TITAN_MASK_THREAD = 1u << 1u,
    TITAN_MASK_IMAGE = 1u << 2u,
    TITAN_MASK_REGISTRY = 1u << 3u,
    TITAN_MASK_ALL = TITAN_MASK_PROCESS | TITAN_MASK_THREAD | TITAN_MASK_IMAGE | TITAN_MASK_REGISTRY
};

enum {
    TITAN_DRIVER_PROCESS_CREATE = 1,
    TITAN_DRIVER_PROCESS_EXIT,
    TITAN_DRIVER_THREAD_CREATE,
    TITAN_DRIVER_THREAD_EXIT,
    TITAN_DRIVER_IMAGE_MAP,
    TITAN_DRIVER_REGISTRY_POST
};

enum {
    TITAN_EVENT_NAME_TRUNCATED = 1u << 0u,
    TITAN_EVENT_PROCESS_EXACT_OPEN_NAME = 1u << 1u,
    TITAN_EVENT_KERNEL_IMAGE = 1u << 2u
};

typedef struct TITAN_DRIVER_REQUEST {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 arg;
    TITAN_UINT32 reserved;
} TITAN_DRIVER_REQUEST;

typedef struct TITAN_DRIVER_HEALTH {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 known_mask;
    TITAN_UINT32 available_mask;
    TITAN_UINT32 enabled_mask;
    TITAN_UINT32 shard_count;
    TITAN_UINT32 capacity;
    TITAN_UINT32 queued;
    TITAN_UINT64 qpc_frequency;
    TITAN_UINT64 qpc_now;
    TITAN_UINT64 attempts;
    TITAN_UINT64 enqueued;
    TITAN_UINT64 dropped_full;
    TITAN_UINT64 dropped_busy;
    TITAN_UINT64 discarded_session;
    TITAN_INT32 process_status;
    TITAN_INT32 thread_status;
    TITAN_INT32 image_status;
    TITAN_INT32 registry_status;
} TITAN_DRIVER_HEALTH;

typedef struct TITAN_DRIVER_BATCH {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 count;
    TITAN_UINT32 event_size;
    TITAN_UINT64 epoch;
    TITAN_UINT64 qpc_now;
} TITAN_DRIVER_BATCH;

typedef struct TITAN_DRIVER_TIMING {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT64 qpc_frequency;
    TITAN_UINT64 entry_qpc;
    TITAN_UINT64 ready_qpc;
    TITAN_UINT64 lifecycle_buffer_bytes;
} TITAN_DRIVER_TIMING;

typedef struct TITAN_DRIVER_MODULES {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 count;
    TITAN_UINT32 entry_size;
    TITAN_UINT64 first_qpc;
    TITAN_UINT64 last_qpc;
} TITAN_DRIVER_MODULES;

typedef struct TITAN_DRIVER_MODULE {
    TITAN_UINT64 base;
    TITAN_UINT32 image_size;
    TITAN_UINT16 path_bytes;
    TITAN_UINT16 reserved;
    char path[TITAN_DRIVER_MODULE_PATH];
} TITAN_DRIVER_MODULE;

typedef struct TITAN_DRIVER_EVENT {
    TITAN_UINT64 qpc;
    TITAN_UINT64 sequence;
    TITAN_UINT64 pid;
    TITAN_UINT64 tid;
    TITAN_UINT64 related_pid;
    TITAN_UINT64 value;
    TITAN_UINT64 creator_pid;
    TITAN_UINT32 kind;
    TITAN_UINT32 flags;
    TITAN_UINT32 cpu_index;
    TITAN_INT32 status;
    TITAN_UINT16 cpu_group;
    TITAN_UINT16 cpu_number;
    TITAN_UINT16 name_chars;
    TITAN_UINT16 reserved;
    TITAN_UINT16 name[TITAN_DRIVER_NAME_CHARS];
} TITAN_DRIVER_EVENT;

#if defined(__cplusplus)
#define TITAN_DRIVER_ASSERT static_assert
#else
#define TITAN_DRIVER_ASSERT _Static_assert
#endif

TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_REQUEST) == 16, "TITAN request ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_HEALTH) == 104, "TITAN health ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_BATCH) == 32, "TITAN batch header ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_MODULES) == 32, "TITAN module snapshot header ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_MODULE) == 272, "TITAN module snapshot entry ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_EVENT) == 592, "TITAN event ABI");
TITAN_DRIVER_ASSERT(offsetof(TITAN_DRIVER_EVENT, name) == 80, "TITAN name ABI");

#undef TITAN_DRIVER_ASSERT
#endif
