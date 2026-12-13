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
/* Available only in builds with TITAN_ENABLE_WORKLOAD_STOP. */
#define TITAN_IOCTL_STOP_WORKLOAD TITAN_DRIVER_CTL(0x805u)
/* Clears PPL protection for one PID. Admin-only control device. */
#define TITAN_IOCTL_UNPROTECT_PROCESS TITAN_DRIVER_CTL(0x806u)
/* Clears PPL protection, then calls ZwTerminateProcess on the same PID. */
#define TITAN_IOCTL_TERMINATE_PROCESS TITAN_DRIVER_CTL(0x807u)
#define TITAN_IOCTL_PROCESS_SNAPSHOT TITAN_DRIVER_CTL(0x808u)
#define TITAN_IOCTL_THREAD_SNAPSHOT TITAN_DRIVER_CTL(0x809u)
#define TITAN_IOCTL_PROCESS_ACTION TITAN_DRIVER_CTL(0x80Au)
#define TITAN_IOCTL_NETWORK_SNAPSHOT TITAN_DRIVER_CTL(0x80Bu)

#define TITAN_DRIVER_PROCESS_LIMIT 1024u
#define TITAN_DRIVER_THREAD_LIMIT 16384u
#define TITAN_DRIVER_PATH_CHARS 520u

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

typedef struct TITAN_DRIVER_PROCESS {
    TITAN_UINT64 pid;
    TITAN_UINT64 parent_pid;
    TITAN_UINT64 creation;
    TITAN_UINT64 kernel_time;
    TITAN_UINT64 user_time;
    TITAN_UINT64 read_bytes;
    TITAN_UINT64 write_bytes;
    TITAN_UINT64 other_bytes;
    TITAN_UINT64 working_set;
    TITAN_UINT64 private_bytes;
    TITAN_UINT64 virtual_bytes;
    TITAN_UINT32 thread_count;
    TITAN_UINT32 handle_count;
    TITAN_UINT32 session_id;
    TITAN_UINT32 protection;
    TITAN_UINT32 flags;
    TITAN_UINT32 name_chars;
    TITAN_UINT32 path_chars;
    TITAN_UINT16 name[TITAN_DRIVER_NAME_CHARS];
    TITAN_UINT16 path[TITAN_DRIVER_PATH_CHARS];
} TITAN_DRIVER_PROCESS;

enum {
    TITAN_PROCESS_FLAG_PROTECTED = 1u << 0u,
    TITAN_PROCESS_FLAG_PPL = 1u << 1u
};

typedef struct TITAN_DRIVER_PROCESS_SNAPSHOT {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 count;
    TITAN_UINT32 entry_size;
    TITAN_UINT64 qpc_frequency;
    TITAN_UINT64 qpc_now;
} TITAN_DRIVER_PROCESS_SNAPSHOT;

typedef struct TITAN_DRIVER_THREAD {
    TITAN_UINT64 pid;
    TITAN_UINT64 tid;
    TITAN_UINT64 creation;
    TITAN_UINT64 kernel_time;
    TITAN_UINT64 user_time;
    TITAN_UINT32 state;
    TITAN_UINT32 wait_reason;
    TITAN_INT32 priority;
    TITAN_INT32 base_priority;
    TITAN_UINT32 context_switches;
    TITAN_UINT32 reserved;
} TITAN_DRIVER_THREAD;

typedef struct TITAN_DRIVER_THREAD_SNAPSHOT {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 count;
    TITAN_UINT32 entry_size;
    TITAN_UINT64 qpc_frequency;
    TITAN_UINT64 qpc_now;
} TITAN_DRIVER_THREAD_SNAPSHOT;

typedef struct TITAN_DRIVER_ACTION {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 pid;
    TITAN_UINT32 tid;
    TITAN_UINT32 action;
    TITAN_UINT32 reserved;
    TITAN_UINT64 creation;
} TITAN_DRIVER_ACTION;

enum {
    TITAN_ACTION_TERMINATE = 1,
    TITAN_ACTION_SUSPEND,
    TITAN_ACTION_RESUME
};

typedef struct TITAN_DRIVER_NETWORK {
    TITAN_UINT64 pid;
    TITAN_UINT64 incoming;
    TITAN_UINT64 outgoing;
} TITAN_DRIVER_NETWORK;

typedef struct TITAN_DRIVER_NETWORK_SNAPSHOT {
    TITAN_UINT32 version;
    TITAN_UINT32 size;
    TITAN_UINT32 count;
    TITAN_UINT32 entry_size;
    TITAN_UINT64 qpc_frequency;
    TITAN_UINT64 qpc_now;
} TITAN_DRIVER_NETWORK_SNAPSHOT;

#if defined(__cplusplus)
#define TITAN_DRIVER_ASSERT static_assert
#else
/* C89-compatible assertion: works even when the WDK project does not pass /std:c17. */
#define TITAN_DRIVER_ASSERT_CAT_(a, b) a##b
#define TITAN_DRIVER_ASSERT_CAT(a, b) TITAN_DRIVER_ASSERT_CAT_(a, b)
#define TITAN_DRIVER_ASSERT(cond, msg) \
    typedef char TITAN_DRIVER_ASSERT_CAT(titan_abi_assert_, __LINE__)[(cond) ? 1 : -1]
#endif

TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_REQUEST) == 16, "TITAN request ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_HEALTH) == 104, "TITAN health ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_BATCH) == 32, "TITAN batch header ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_MODULES) == 32, "TITAN module snapshot header ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_MODULE) == 272, "TITAN module snapshot entry ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_EVENT) == 592, "TITAN event ABI");
TITAN_DRIVER_ASSERT(offsetof(TITAN_DRIVER_EVENT, name) == 80, "TITAN name ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_PROCESS) == 1672, "TITAN process ABI");
TITAN_DRIVER_ASSERT(offsetof(TITAN_DRIVER_PROCESS, name) == 116, "TITAN process name ABI");
TITAN_DRIVER_ASSERT(offsetof(TITAN_DRIVER_PROCESS, path) == 628, "TITAN process path ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_PROCESS_SNAPSHOT) == 32, "TITAN process snapshot ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_THREAD) == 64, "TITAN thread ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_THREAD_SNAPSHOT) == 32, "TITAN thread snapshot ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_ACTION) == 32, "TITAN action ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_NETWORK) == 24, "TITAN network ABI");
TITAN_DRIVER_ASSERT(sizeof(TITAN_DRIVER_NETWORK_SNAPSHOT) == 32, "TITAN network snapshot ABI");

#undef TITAN_DRIVER_ASSERT
#endif
