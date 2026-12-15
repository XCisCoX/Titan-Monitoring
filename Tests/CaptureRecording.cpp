#include "Dashboard/CaptureRecording.hpp"
#include "Dashboard/Session.hpp"
#include "StorageEngine/WinSqlite.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace titan;
using namespace titan::dashboard;

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

std::shared_ptr<const Snapshot> wait(Session& session) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (!session.snapshot()->finished && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    require(session.snapshot()->finished, "Recording worker did not finish");
    return session.snapshot();
}
std::vector<char> read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    LARGE_INTEGER ticks{}; QueryPerformanceCounter(&ticks);
    const auto directory = std::filesystem::temp_directory_path() /
        (L"TitanRecordingTests-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(ticks.QuadPart));
    std::filesystem::create_directory(directory);
    const auto cleanup = [&] {
        // Only remove files this test created in its unique folder; never recurse.
        for (const auto& entry : std::filesystem::directory_iterator(directory))
            if (entry.is_regular_file()) std::filesystem::remove(entry.path());
        std::filesystem::remove(directory);
    };
    try {
        for (unsigned mask = 0; mask <= CaptureSelection::all; ++mask)
            require(CaptureSelection::from_mask(mask).mask() == mask, "Category mask round trip failed");
        auto selection = CaptureSelection::from_mask(1u << 5);
        const auto selected = selection.trace_options();
        require(selected.mode == TraceOptions::Mode::custom && selected.custom.registry &&
            !selected.custom.cpu && !selected.custom.scheduler && !selected.custom.disk &&
            !selected.custom.files && !selected.custom.network && !selected.custom.interrupts &&
            !selected.custom.virtual_memory && !selected.pool_tracing && !selected.driver_io,
            "Unselected collectors were enabled");
        const auto full = CaptureSelection::from_mask(CaptureSelection::all).trace_options();
        require(full.stack_sampling && full.pool_tracing && full.driver_io && full.custom.registry &&
            full.custom.virtual_memory && full.providers.size() == 2, "Full capture options missing");

        const auto recording = directory / L"capture.titan";
        TraceOptions options; options.input = argv[1];
        {
            Session session(options, {}, {recording.wstring(), false, 0x1ff});
            const auto result = wait(session);
            if (!result->error.empty()) std::cerr << result->error << '\n';
            require(result->status == ERROR_SUCCESS && result->recording_saved && result->total == 19,
                "ETW recording was not saved successfully");
        }
        require(std::filesystem::exists(recording) && !std::filesystem::exists(recording.wstring() + L".partial"),
            "Finalized recording or temporary file state is wrong");
        std::vector<Event> saved;
        const auto replay = replay_archive(recording.wstring(), [&](const Event& e) { saved.push_back(e); }, {});
        require(!replay.partial_recording && saved.size() == 20 && saved.front().value == 0x1ff,
            "Recording lost events or category metadata");
        require(saved.front().name == "TITAN capture categories (bit mask)", "Capture metadata missing");
        const auto before = read(recording);
        {
            Session duplicate(options, {}, {recording.wstring(), false, 0});
            require(wait(duplicate)->status != ERROR_SUCCESS, "Existing recording was overwritten");
        }
        require(read(recording) == before, "Existing recording changed");

        options.input = (directory / L"missing.etl").wstring();
        const auto failed = directory / L"failed.titan";
        {
            Session session(options, {}, {failed.wstring(), false, 0});
            const auto result = wait(session);
            require(result->status != ERROR_SUCCESS && !result->recording_saved, "Failed capture reported success");
        }
        require(!std::filesystem::exists(failed) && std::filesystem::exists(failed.wstring() + L".partial"),
            "Failed capture did not retain an incomplete file");
        const auto partial = replay_archive(failed.wstring() + L".partial", [](const Event&) {}, {});
        require(partial.partial_recording, "Failed recording was sealed as complete");

        const auto attachment = directory / L"packets.etl";
        std::vector<char> payload(1'200'123);
        std::uint32_t random = 17;
        for (auto& byte : payload) { random ^= random << 13; random ^= random >> 17; random ^= random << 5; byte = char(random); }
        { std::ofstream output(attachment, std::ios::binary); output.write(payload.data(), payload.size()); }
        const auto packed = directory / L"packets.titan";
        {
            ArchiveWriter writer(packed.wstring(), 2 * 1024 * 1024, false);
            Event event; event.kind = Kind::custom; event.name = "with packet attachment";
            writer.append(event);
            writer.attach_file("packets.etl", attachment.wstring());
            bool rejected{};
            try { writer.attach_file("../escape.etl", attachment.wstring()); } catch (...) { rejected = true; }
            require(rejected, "Attachment traversal was accepted");
            writer.finish({});
        }
        require(archive_attachments(packed.wstring()) == std::vector<std::string>{"packets.etl"}, "Packet attachment list failed");
        const auto exported = directory / L"exported.etl";
        extract_archive_attachment(packed.wstring(), "packets.etl", exported.wstring());
        require(read(exported) == payload, "Packet bytes changed during archive round trip");
        bool overwrite_rejected{};
        try { extract_archive_attachment(packed.wstring(), "packets.etl", exported.wstring()); }
        catch (...) { overwrite_rejected = true; }
        require(overwrite_rejected && read(exported) == payload, "Packet export overwrote an existing file");
        std::uint64_t events{};
        replay_archive(packed.wstring(), [&](const Event&) { ++events; }, {});
        require(events == 1, "Attachments broke event replay");

        { sqlite::Connection db(packed.wstring(), sqlite::read_write);
          db.sql("UPDATE attachments SET raw=2147483647 WHERE part=0;"); }
        const auto corrupt = directory / L"corrupt.etl";
        bool corrupt_rejected{};
        try { extract_archive_attachment(packed.wstring(), "packets.etl", corrupt.wstring()); }
        catch (...) { corrupt_rejected = true; }
        require(corrupt_rejected && !std::filesystem::exists(corrupt), "Corrupt packet attachment was exported");

        CpuUsageRecording cpu;
        cpu.start(); std::this_thread::sleep_for(std::chrono::milliseconds(1300)); cpu.stop();
        const auto readings = cpu.take();
        bool system{}, process{};
        for (const auto& event : readings) {
            if (event.name == "System CPU usage (% x 1000)") system = event.has_value && event.value <= 100000;
            if (event.pid == GetCurrentProcessId()) process = event.has_value && event.source_sequence != 0;
        }
        require(system && process, "CPU usage recording did not produce system and process measurements");
        cleanup();
        std::cout << "Capture recording, failure recovery, packet attachments and CPU usage passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\nEvidence: " << directory << '\n';
        return 1;
    }
}
