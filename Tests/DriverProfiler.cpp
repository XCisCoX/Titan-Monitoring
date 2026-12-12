#include "Collector/ETW/Decode.hpp"
#include "CorrelationEngine/DriverProfiler.hpp"
#include <array>
#include <cstring>
#include <iostream>

#define CHECK(condition) do { if (!(condition)) { std::cerr << __LINE__ << ": " #condition << '\n'; return 1; } } while (false)

using namespace titan;
namespace {
constexpr std::uint64_t kernel_base = 0xFFFFF800'00000000;
constexpr std::uint64_t driver_base = kernel_base + 0x10000;
constexpr std::uint64_t other_base = kernel_base + 0x20000;

Event event(Kind kind, double seconds, std::uint64_t address = 0) {
    Event output;
    output.kind = kind;
    output.raw = static_cast<std::int64_t>(seconds * 1000.);
    output.seconds = seconds;
    output.address = address;
    return output;
}

Event image(Kind kind, double seconds, std::uint64_t base, const char* name, unsigned stamp = 5) {
    auto output = event(kind, seconds, base);
    output.pid = 0;
    output.has_value = true;
    output.value = 0x1000;
    output.name = name;
    output.image_stamp = stamp;
    return output;
}

struct Capture {
    DriverProfiler profiler;
    Correlation correlation;
    TraceStats trace;
    Capture() { trace.clock_frequency = 1000; }
    void add(const Event& e) {
        const auto result = correlation.consume(e);
        profiler.consume(e, result, correlation.kernel_images(), trace);
    }
    DriverReport finish() {
        profiler.finish(correlation.kernel_images());
        return profiler.report(trace);
    }
};

const DriverUsage& find(const DriverReport& report, std::string_view path) {
    for (const auto& usage : report.drivers) if (usage.path == path) return usage;
    throw std::runtime_error("Driver absent from result");
}

template<class T, std::size_t N> void put(std::array<unsigned char, N>& bytes, std::size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}
}

int main() {
    ModuleTracker tracker;
    tracker.consume(image(Kind::image_load, 1, driver_base, "first.sys", 6));
    tracker.consume(image(Kind::image_unload, 5, driver_base, "first.sys", 6));
    tracker.consume(image(Kind::image_load, 6, driver_base, "second.sys", 7));
    CHECK(tracker.resolve(driver_base + 32, 4000)->image->path == "first.sys");
    CHECK(!tracker.resolve(driver_base + 32, 5000));
    CHECK(tracker.resolve(driver_base + 32, 6000)->image->path == "second.sys");
    tracker.consume(image(Kind::image_unload, 4, driver_base, "first.sys", 6));
    CHECK(tracker.resolve(driver_base + 32, 7000)->image->path == "second.sys");
    tracker.consume(event(Kind::loss, 8));
    CHECK(!tracker.resolve(driver_base + 32, 7000));
    tracker.consume(image(Kind::image_unload, 10, driver_base, "third.sys", 8));
    tracker.consume(image(Kind::image_load, 9, driver_base, "third.sys", 8));
    CHECK(!tracker.resolve(driver_base, 11'000));
    auto inventory = image(Kind::image_load, 10, driver_base, "fourth.sys", 0);
    inventory.source_flags = reconciled_image_flag;
    inventory.rundown = true;
    tracker.consume(inventory);
    CHECK(tracker.resolve(driver_base, 10'000)->image->path == "fourth.sys");
    auto other_snapshot = image(Kind::image_unload, 12, driver_base, "fourth.sys", 0);
    other_snapshot.source_flags = reconciled_image_flag;
    tracker.consume(other_snapshot);
    const auto retired = tracker.resolve(driver_base, 11'000);
    CHECK(retired && retired->image->end_raw == 12'000 && !retired->image->unload_seconds);

    EVENT_RECORD record{};
    record.EventHeader.Flags = EVENT_HEADER_FLAG_64_BIT_HEADER | EVENT_HEADER_FLAG_CLASSIC_HEADER;
    record.EventHeader.ProviderId = pool_provider;
    record.EventHeader.EventDescriptor.Version = 2;
    record.EventHeader.EventDescriptor.Opcode = 32;
    std::array<unsigned char, 24> payload{};
    put(payload, 0, std::uint32_t{512});
    put(payload, 4, std::uint32_t{0x546E6F4D});
    put(payload, 8, std::uint64_t{1536});
    put(payload, 16, std::uint64_t{kernel_base + 0x100000});
    record.UserData = payload.data();
    record.UserDataLength = static_cast<USHORT>(payload.size());
    Event decoded;
    CHECK(decode(record, decoded) && decoded.kind == Kind::pool_allocate && decoded.value == 1536 &&
          decoded.peer == 0x546E6F4D && decoded.source_flags == 512 && decoded.address == kernel_base + 0x100000);
    record.UserDataLength = 23;
    CHECK(!decode(record, decoded));
    record.EventHeader.ProviderId = performance_provider;
    record.EventHeader.EventDescriptor.Opcode = 47;
    put(payload, 0, std::uint64_t{driver_base + 12});
    put(payload, 8, std::uint32_t{20});
    put(payload, 12, std::uint16_t{17});
    record.UserDataLength = 16;
    CHECK(decode(record, decoded) && decoded.kind == Kind::pmc_sample && decoded.id == 17 && decoded.tid == 20);
    record.EventHeader.ProviderId = GUID{0x3d6fa8d4,0xfe05,0x11d0,{0x9d,0xda,0x00,0xc0,0x4f,0xd7,0xba,0x7c}};
    record.EventHeader.EventDescriptor.Opcode = 34;
    std::array<unsigned char, 36> dispatch{};
    put(dispatch, 0, std::uint32_t{3});
    put(dispatch, 8, std::uint64_t{driver_base + 16});
    put(dispatch, 24, std::uint64_t{other_base});
    put(dispatch, 32, std::uint32_t{17});
    record.UserData = dispatch.data();
    record.UserDataLength = static_cast<USHORT>(dispatch.size());
    decoded = {};
    CHECK(decode(record, decoded) && decoded.kind == Kind::irp_call && decoded.id == 3 &&
        decoded.address == driver_base + 16 && decoded.source_sequence == other_base && decoded.value == 17);
    record.UserDataLength = static_cast<USHORT>(dispatch.size() - 1);
    CHECK(!decode(record, decoded));

    Capture capture;
    capture.add(image(Kind::image_load, 0, kernel_base, "ntoskrnl.exe"));
    capture.add(image(Kind::image_load, 0, driver_base, "example.sys"));
    capture.add(image(Kind::image_load, 0, other_base, "other.sys"));
    auto interval = event(Kind::profile_interval, .1);
    interval.value = 10'000;
    interval.peer = 2;
    interval.has_value = true;
    capture.add(interval);
    auto sample = event(Kind::sample, 1.1, driver_base + 16);
    sample.tid = 40;
    sample.cpu = 65;
    capture.add(sample);
    auto stack = event(Kind::stack, 1.101);
    stack.tid = sample.tid;
    stack.related_raw = sample.raw;
    stack.frames = {sample.address, sample.address, other_base + 32};
    capture.add(stack);
    auto unknown = event(Kind::sample, 1.2, 0x1234);
    capture.add(unknown);
    auto idle = event(Kind::sample, 1.3, kernel_base + 16);
    idle.tid = 0;
    capture.add(idle);
    auto alloc = event(Kind::pool_allocate, 1.4, kernel_base + 0x100000);
    alloc.has_value = true;
    alloc.value = 4096;
    alloc.tid = 46;
    alloc.source_flags = 512;
    alloc.peer = 0x546E6F4D;
    capture.add(alloc);
    auto pool_stack = event(Kind::stack, 1.401);
    pool_stack.tid = alloc.tid;
    pool_stack.related_raw = alloc.raw;
    pool_stack.frames = {kernel_base + 8, driver_base + 64, other_base + 2};
    capture.add(pool_stack);
    capture.add(event(Kind::unknown, 2));
    auto live_pool = capture.profiler.report(capture.trace);
    CHECK(find(live_pool, "example.sys").pool.nonpaged == 4096);
    CHECK(find(live_pool, "other.sys").pool.allocations == 0);

    auto free = alloc;
    free.kind = Kind::pool_free;
    free.raw = 2100;
    free.seconds = 2.1;
    capture.add(free);
    free.raw++;
    capture.add(free);
    auto dpc = event(Kind::dpc, 2.5, driver_base + 32);
    dpc.related_raw = 2500;
    dpc.has_duration = true;
    dpc.duration_seconds = .0002;
    capture.add(dpc);
    auto irp = event(Kind::irp_call, 2.6, driver_base + 64);
    irp.id = 3;
    irp.source_sequence = kernel_base + 0x300000;
    irp.has_value = true;
    irp.value = 17;
    capture.add(irp);
    irp.kind = Kind::irp_return;
    irp.raw += 100;
    irp.seconds += .1;
    capture.add(irp);
    auto pmc = event(Kind::pmc_sample, 2.9, driver_base + 9);
    pmc.id = 17;
    capture.add(pmc);
    capture.add(event(Kind::unknown, 4));
    const auto report = capture.finish();
    const auto& driver = find(report, "example.sys");
    CHECK(report.kernel_samples == 1 && report.unassigned_samples == 1 && report.delivered_samples == 3);
    CHECK(find(report, "ntoskrnl.exe").session_samples == 0);
    CHECK(driver.session_samples == 1 && driver.inclusive_samples == 1 && driver.stack_samples == 1);
    CHECK(driver.hotspots.size() == 1 && driver.hotspots.front().inclusive == 1);
    CHECK(find(report, "other.sys").inclusive_samples == 1);
    CHECK(driver.estimated_cpu_seconds == .001 && driver.processors.front().first == 65);
    CHECK(driver.current_capacity == .05 && driver.capacity_window_seconds == 1 &&
        driver.cpu_windows && driver.cpu_windows->maximum == .05);
    CHECK(driver.pool.nonpaged == 0 && driver.pool.peak == 4096 && driver.pool.frees == 1 &&
          driver.pool.bytes_freed == 4096 && driver.pool.lifetimes && report.unmatched_frees == 1);
    CHECK(driver.pool.recent_events.size() == 2 && driver.pool.recent_events.front().allocation &&
        driver.pool.recent_events.front().caller_rva == 64 && driver.pool.recent_events.back().lifetime);
    CHECK(driver.dpc.recent && driver.dpc.recent->p99 == .0002 && driver.isr.count == 0);
    CHECK(driver.dpc.maximum_seconds == 2.5 && driver.dpc.maximum_rva == 32 &&
        driver.interrupt_routines.front().events == 1);
    CHECK(driver.irp.count == 1 && driver.irp.timed == 1 && driver.irp_major.front().first == 3);
    CHECK(driver.pmc_sources.size() == 1 && driver.pmc_sources.front().first == 17);
    capture.add(event(Kind::loss, 4.1));
    const auto after_loss = capture.finish();
    CHECK(after_loss.partial && find(after_loss, "example.sys").lifecycle_uncertain);
    return 0;
}
