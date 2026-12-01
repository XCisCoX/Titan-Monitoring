#include "Collector/ETW/Decode.hpp"
#include "CorrelationEngine/Scheduling.hpp"
#include "MetricsEngine/Statistics.hpp"
#include "SDK/TitanInstrumentation.hpp"
#include "Shared/TitanDriver.h"
#include <array>
#include <cstring>
#include <iostream>

#define CHECK(condition) do { if (!(condition)) { std::cerr << __LINE__ << ": " #condition << '\n'; return 1; } } while (false)

int main() {
    const auto stats = titan::distribution({3., 1., 2., 4.});
    CHECK(stats && stats->mean == 2.5 && stats->p50 == 2. && stats->p999 == 4.);
    CHECK(!titan::distribution({}));
    CHECK(TITAN_IOCTL_QUERY == 0x8005e000u);

    EVENT_RECORD record{};
    record.EventHeader.ProviderId = titan::instrumentation::provider;
    record.EventHeader.EventDescriptor.Version = 1;
    record.EventHeader.EventDescriptor.Id = 3;
    std::array<unsigned char, 19> payload{};
    payload[8] = 7;
    payload[16] = 1;
    payload[18] = 'x';
    record.UserData = payload.data();
    record.UserDataLength = static_cast<USHORT>(payload.size());
    titan::Event decoded{};
    CHECK(titan::decode(record, decoded));
    CHECK(decoded.kind == titan::Kind::custom && decoded.has_value && decoded.value == 7 && decoded.name == "x");
    for (unsigned i = 0; i < payload.size(); ++i) {
        record.UserDataLength = static_cast<USHORT>(i);
        CHECK(!titan::decode(record, decoded));
    }

    using titan::Kind;
    titan::Correlation correlation;
    titan::Event event{};
    event.kind = Kind::process_start;
    event.pid = 2;
    event.raw = 100;
    correlation.consume(event);
    event.kind = Kind::thread_start;
    event.tid = 3;
    event.raw = 101;
    correlation.consume(event);
    event.kind = Kind::thread_ready;
    event.seconds = 1;
    correlation.consume(event);
    event.kind = Kind::context_switch;
    event.cpu = 65;
    event.peer = 0;
    event.seconds = 2;
    CHECK(correlation.consume(event).ready_seconds == 1.);
    event.tid = 0;
    event.peer = 3;
    event.seconds = 4;
    const auto interval = correlation.consume(event).running;
    CHECK(interval && interval->thread.start == 101 && interval->process.start == 100 &&
          interval->cpu == 65 && interval->end - interval->begin == 2);
    event.peer = 44;
    CHECK(correlation.consume(event).gap);
    event.kind = Kind::loss;
    CHECK(correlation.consume(event).gap && correlation.gaps() == 2);

    event = {};
    event.kind = Kind::custom;
    event.provider = titan::instrumentation::provider;
    event.version = 1;
    event.id = 1;
    event.activity.Data1 = 1;
    event.name = "span";
    event.seconds = 5;
    CHECK(!correlation.consume(event).instrumented_seconds);
    event.id = 2;
    event.seconds = 5.25;
    CHECK(correlation.consume(event).instrumented_seconds == 0.25);
    CHECK(!correlation.consume(event).instrumented_seconds);

    titan::TraceStats trace_stats;
    titan::TraceOptions invalid;
    invalid.input = L"missing.etl";
    invalid.recording = L"out.etl";
    CHECK(titan::run_trace(invalid, [](auto&) {}, {}, trace_stats) == ERROR_INVALID_PARAMETER);
    invalid.recording.clear();
    CHECK(titan::run_trace(invalid, [](auto&) {}, {}, trace_stats) == ERROR_FILE_NOT_FOUND);
    return 0;
}

