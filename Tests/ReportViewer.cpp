#include "Dashboard/ReportData.hpp"
#include "Dashboard/Session.hpp"
#include "StorageEngine/Archive.hpp"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace titan;
using namespace titan::dashboard;
namespace {
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
std::shared_ptr<const Snapshot> wait(Session& session) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!session.snapshot()->finished && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto result = session.snapshot();
    require(result->finished && result->status == ERROR_SUCCESS, "Report replay failed or timed out");
    return result;
}
std::vector<char> bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
std::uint64_t fixture(const std::filesystem::path& path) {
    ArchiveWriter writer(path.wstring(), 16 * 1024 * 1024, false);
    std::uint64_t count{};
    const auto append = [&](Event event, double seconds) {
        event.seconds = seconds; event.raw = static_cast<std::int64_t>(1'000'000 + seconds * 1'000'000);
        writer.append(event); ++count;
    };
    ReportProcess process;
    process.pid = 7001; process.parent = 42; process.creation = 123456789; process.first_observed = 1'000'000;
    process.threads = 3; process.name = "Recorded Test Workload.exe"; process.path = "C:\\Recorded fixture\\workload.exe";
    Event start; start.kind = Kind::process_start; start.pid = process.pid; start.peer = process.parent; start.name = process.name;
    append(start, 0.);
    for (unsigned i = 0; i < 40'000; ++i) {
        const auto seconds = i / 100.;
        if (i % 100 == 0) {
            ReportSample sample; sample.ram_total = 16.; sample.cores = 8;
            sample.metrics = {{{20. + i / 1000., report_missing}, {4., report_missing}, {.5, .25}, {1., 2.}}};
            append(report_system_event(sample, 0, 0x1ff), seconds);
            append(report_process_event(process, {seconds, 12.5, 128., .4, 8., 4., .1, .3, 5., 7.}, 0, 0x1ff), seconds);
            append(report_thread_event(process.pid, {7002, 300, 400, 500, 600, 8, 2.5, "Recorded worker", true}, 0), seconds);
        }
        Event event; event.kind = i % 2 ? Kind::file : Kind::registry;
        event.pid = process.pid; event.name = "Synthetic report fixture event " + std::to_string(i);
        append(event, seconds);
    }
    TraceStats trace;
    trace.logical_processors = 8; trace.clock_type = 1; trace.clock_frequency = 1'000'000; trace.origin = 1'000'000;
    trace.loss_known = true; trace.os_major = 10; trace.os_build = 22631;
    writer.finish(trace);
    return count;
}
}
int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 3 && std::wstring_view(argv[1]) == L"--fixture") {
            fixture(argv[2]); return 0;
        }
        ReportBuilder builder;
        ReportSample sample; sample.seconds = 2.; sample.cores = 16; sample.ram_total = 32.;
        sample.metrics = {{{37.25, report_missing}, {7., report_missing}, {.125, .5}, {2., 4.}}};
        auto system = report_system_event(sample, 99, 0x1ff); system.seconds = 2.; builder.consume(system);
        ReportProcess process; process.pid = 5; process.creation = 123; process.threads = 2;
        process.name = "recorded.exe"; process.path = "Z:\\a missing installation\\recorded.exe";
        auto app = report_process_event(process, {2., 2.5, 96., 1., 2., 3., 4., 5., 6., 7.}, 100, 0x1ff);
        app.seconds = 2.; builder.consume(app);
        const auto reconstructed = builder.snapshot(16);
        require(reconstructed->dashboard_samples && reconstructed->samples.back().metrics[0][0] == 37.25 &&
            reconstructed->samples.back().ram_total == 32. && reconstructed->processes.size() == 1 &&
            reconstructed->processes[0].path == process.path && reconstructed->processes[0].points.back().cpu == 2.5 &&
            reconstructed->processes[0].points.back().read_iops == 6., "Dashboard measurements did not round trip exactly");
        ReportBuilder restricted;
        auto cpu_only = report_system_event(sample, 100, 1); cpu_only.seconds = 1.; restricted.consume(cpu_only);
        const auto only = restricted.snapshot(16);
        require(only->samples.back().metrics[0][0] == 37.25 && std::isnan(only->samples.back().metrics[1][0]) &&
            std::isnan(only->samples.back().ram_total), "Unselected metrics were fabricated");
        auto fallback = cpu_only; fallback.id = 100; fallback.pid = 55; fallback.source_sequence = 999;
        fallback.has_value = true; fallback.value = 1250; fallback.name = "Process CPU usage (% x 1000): fallback.exe";
        restricted.consume(fallback);
        require(restricted.snapshot(16)->processes[0].points.back().cpu == 1.25,
            "System snapshots hid process CPU measurements when the query driver was unavailable");
        system.frames.clear(); builder.consume(system);
        require(builder.snapshot(16)->malformed == 1, "Malformed dashboard data was accepted");
        for (unsigned i = 3; i < 80; ++i) {
            app.seconds = i; builder.consume(app);
        }
        require(builder.snapshot(16)->processes[0].points.size() == report_history, "Process history exceeded the chart capacity");
        // A reused PID is a separate historical process instance.
        process.creation = 456;
        auto reused = report_process_event(process, {80., 1., 2.}, 200, 0x1ff); reused.seconds = 80.; builder.consume(reused);
        require(builder.snapshot(16)->processes.size() == 2, "Reused PIDs were merged");

        const auto path = std::filesystem::temp_directory_path() /
            (L"TitanReportTests-" + std::to_wstring(GetCurrentProcessId()) + L".titan");
        const auto total = fixture(path);
        const auto original = bytes(path);
        {
            Session session({}, path.wstring());
            auto report = wait(session);
            require(report->total == total && report->rows.size() == retained_events && report->rows.front().id == 1 &&
                report->paged && report->report && report->report->samples.back().metrics[0][0] == 59.9,
                "Report did not reconstruct its full stream and last measurements");
            std::uint64_t visited = report->rows.size();
            while (visited < total) {
                session.seek(INFINITY, visited); report = wait(session);
                require(!report->rows.empty() && report->rows.front().id == visited + 1, "Report page skipped or duplicated an event");
                visited += report->rows.size();
            }
            require(visited == total, "Not every recorded event was reachable");
            session.seek(20.); report = wait(session);
            require(report->last <= 20. && report->report->samples.back().seconds == 20. &&
                report->report->samples.back().metrics[0][0] == 22., "Report time navigation showed measurements from another time");
            require(report->report->processes[0].thread_details.at(7002).name == "Recorded worker", "Recorded threads disappeared");
        }
        require(bytes(path) == original, "Report Viewer changed the source recording");
        std::filesystem::remove(path);
        std::cout << "Report reconstruction, missing metrics, PID reuse, all event pages, time navigation and source immutability passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
