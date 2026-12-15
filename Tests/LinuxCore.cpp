#include "Platform/Linux/Monitor.hpp"
#include "Platform/Linux/Procfs.hpp"
#include "Shared/Utf.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

using namespace titan;
using namespace titan::linux_monitor;
namespace {
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
std::vector<char> bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary); return {std::istreambuf_iterator<char>(input), {}};
}
}
int main() {
    std::filesystem::path file;
    try {
        ProcessStat process;
        require(parse_process_stat("12 (a process ) name) S 1 2 3 4 5 6 7 8 9 10 101 202 0 0 20 0 4 0 1000 10000 30", process), "Process stat parser rejected a valid name");
        require(process.pid == 12 && process.name == "a process ) name" && process.cpu == 303 && process.start == 1000 && process.resident == 30,
            "Process stat fields were shifted by a name containing spaces/parentheses");
        require(!parse_process_stat("12 malformed", process), "Malformed procfs data was accepted");
        Event event; event.kind = Kind::custom; event.pid = 42; event.raw = 123; event.seconds = 2.;
        event.name = std::string("test\0payload", 12); event.frames = {1, 2, 3};
        std::vector<unsigned char> encoded; encode_event(encoded, event);
        std::span<const unsigned char> input(encoded); Event decoded;
        require(decode_event(input, decoded) && input.empty() && decoded.name == event.name && decoded.frames == event.frames, "Collector protocol changed an event");
        for (std::size_t length = 0; length < encoded.size(); ++length) {
            std::span<const unsigned char> truncated(encoded.data(), length); Event value;
            require(!decode_event(truncated, value), "Collector accepted a truncated event");
        }
        event.kind = Kind::network; event.id = packet_id; event.source_flags = 1;
        require(select_categories(event, supported_categories).source_flags == 1, "Category selection lost packet truncation evidence");
        require(!category_selected(event, default_categories) && category_selected(event, supported_categories), "Raw packet capture was enabled without selection");
        ProcfsSampler sampler;
        const auto first = sampler.sample(true, true);
        require(!first.events.empty() && first.owners.contains(getpid()), "Live procfs collection missed its own process");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        const auto second = sampler.sample(true, true);
        dashboard::ReportBuilder model; for (const auto& value : second.events) model.consume(value);
        const auto view = model.snapshot(0);
        require(!view->samples.empty() && std::isfinite(view->samples.back().metrics[0][0]) && view->samples.back().cores > 0 &&
            std::isfinite(view->samples.back().ram_total), "System CPU/memory collection did not produce real interval measurements");

        file = std::filesystem::temp_directory_path() / ("titan-linux-test-" + std::to_string(getpid()) + "-" + std::to_string(monotonic_ns()) + "-\xce\x94.titan");
        {
            Monitor capture("/nonexistent-titan-test-service.sock", default_categories, file);
            std::this_thread::sleep_for(std::chrono::milliseconds(2300)); capture.stop();
            while (!capture.snapshot()->finished) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            require(capture.snapshot()->saved && std::filesystem::exists(file), "Linux recording was not finalized");
        }
        const auto original = bytes(file);
        {
            Monitor replay(file, INFINITY, 0);
            while (!replay.snapshot()->finished) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            require(replay.snapshot()->error.empty() && replay.snapshot()->report && replay.snapshot()->report->samples.size() > 1,
                "Report Viewer did not reconstruct Linux dashboard measurements");
        }
        require(bytes(file) == original, "Report replay changed the source file");
        std::filesystem::remove(file);
        const auto unicode = std::string("Titan \xce\x94 recording");
        require(utf8(widen_utf8(unicode)) == unicode, "Portable UTF-8 filenames were not preserved");
        std::puts("Linux procfs, protocol, packet opt-in, recording, replay and Unicode tests passed"); return 0;
    } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
