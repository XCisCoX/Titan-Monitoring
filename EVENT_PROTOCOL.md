# Event and recording protocol

## Kernel ABI revision 1

`Shared/TitanDriver.h` defines the ABI using fixed-width integers. All operations use METHOD_BUFFERED and both access bits. Open `\\.\TitanMonitor` with `GENERIC_READ | GENERIC_WRITE` as LocalSystem. The device permits a single open file object.

| Request | Input | Output |
|---|---|---|
| QUERY | 16 bytes, version 0 or 1, argument 0 | 104-byte health record |
| CONFIGURE | 16 bytes, version 1, argument is a subset of available mask | No output |
| READ | 16 bytes, version 1, argument 1–128 | 32-byte header then 592-byte records |
| TIMING | 16 bytes, version 1, argument 0 | 40-byte record with QPC frequency, entry/ready timestamps and lifecycle buffer bytes |
| MODULES | 16 bytes, version 1, maximum entry count 1–2048 | 32-byte header with an observation bracket and up to 2048 272-byte entries with numeric base, mapped size and length-delimited native path |
| STOP_WORKLOAD | 16 bytes, version 1, argument 0. Available in fixture test builds only. | No output. Windows unload status for the fixed `TitanWorkload` test service. |

All requests set the input size and zero the reserved field. The batch header size covers the header. Returned bytes are the header plus count times event size. Counts and byte lengths must agree before reading the records. The version negotiation, queue capacity, coverage mask, source status and loss counters come from QUERY.

TitanService forwards each validated lifecycle record in provider `{9CA85FBA-B156-4FF1-B7F5-597D36A74FB8}`, ETW event ID 1 version 1. Its outer raw timestamp is ETW emission time. The contained QPC is the callback observation time. For a common-QPC stream their difference is callback-to-delivery latency. ETW, driver and UI loss counters represent different points in the pipeline. The optional module snapshot stays inside the LocalSystem service. Its addresses and the raw pointers and stacks of other ETW events are excluded from the desktop feed.

## Normalized event

`Collector/Trace.hpp` preserves the primary raw timestamp, provider, descriptor, activity GUID and any known subject identifiers. `unknown_id` is encoded as blank CSV or null JSON. Numeric fields vary by source. Raw addresses are observed ETW instruction/module addresses or documented ETW correlation tokens. Kernel driver records omit kernel pointers.

## User instrumentation

Provider `{0DCF92AF-4EA2-4FC9-A86A-E9C023A44F92}` carries version 1 event IDs 1–4 for begin, end, counter and event. Its payload is little-endian uint64 correlation, uint64 value, uint16 UTF-8 byte length, then up to 240 bytes. Use `TITAN_SCOPE`, or provide the same nonzero GUID to `TITAN_BEGIN` and `TITAN_END`. Instrumented elapsed time includes waiting and preemption.

## Archive schema

The SQLite application ID is 1414091841. Writers emit schema 5, and readers also accept schema 4. Schema 5 adds capture OS, logical processor and boot/session clock metadata and event kinds for CPU interval, pool, IRP and PMC observations. `chunks` is ordered by its primary key and indexed by its minimum and maximum normalized times. Each row declares its count, expanded size and a checksummed independent Zstandard frame. The binary encoding explicitly serializes fixed fields in little endian and bounded UTF-8 names and addresses. SQLite transactions commit the chunk and any retention evictions together. The `trace` row records whether capture metadata was sealed. Uncommitted staging data is lost on abrupt termination.

