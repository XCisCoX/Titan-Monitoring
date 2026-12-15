#include "StorageEngine/Archive.hpp"
#include "Platform/Linux/Monitor.hpp"
#include "Shared/Utf.hpp"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>
#include <chrono>
#include <thread>

#ifndef TITAN_VERSION
#define TITAN_VERSION "0.2.0"
#endif

namespace {

void usage() {
    std::puts(
        "Titan Monitor archive CLI\n"
        "\n"
        "Usage:\n"
        "  TitanMonitorCLI --archive-input <file.titan> [--stats]\n"
        "  TitanMonitorCLI --version\n"
        "  TitanMonitorCLI --capture <file.titan> --seconds <N> [--categories MASK] [--socket PATH]\n"
        "\n"
        "The Linux package also includes TitanDashboard, TitanReportViewer\n"
        "and titan-monitor.service. Collection uses existing Linux interfaces.");
}

}

int main(int argc, char** argv) {
    std::filesystem::path archive;
    bool stats = false;
    std::filesystem::path recording;
    std::string socket = "/run/titan-monitor/collector.sock";
    unsigned seconds = 5, categories = titan::linux_monitor::default_categories;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);
        if (argument == "--version") {
            std::printf("Titan Monitor %s (Linux monitoring and archive CLI)\n", TITAN_VERSION);
            return 0;
        }
        if (argument == "--help" || argument == "-h") {
            usage();
            return 0;
        }
        if (argument == "--archive-input" || argument == "--input") {
            if (++i >= argc) {
                std::fputs("Missing archive path.\n", stderr);
                return 2;
            }
            archive = std::filesystem::path(argv[i]);
            continue;
        }
        if (argument == "--stats") {
            stats = true;
            continue;
        }
        if ((argument == "--capture" || argument == "--seconds" || argument == "--categories" || argument == "--socket") && i + 1 < argc) {
            try {
                const std::string value(argv[++i]);
                if (argument == "--capture") recording = value;
                else if (argument == "--socket") socket = value;
                else if (argument == "--seconds") seconds = static_cast<unsigned>(std::stoul(value));
                else categories = static_cast<unsigned>(std::stoul(value, nullptr, 0));
            } catch (...) { std::fputs("Invalid capture argument\n", stderr); return 2; }
            continue;
        }
        std::fprintf(stderr, "Unknown option: %s\n", argv[i]);
        return 2;
    }

    if (!recording.empty()) {
        if (seconds < 1 || seconds > 86400 || (categories & ~titan::linux_monitor::supported_categories)) return 2;
        titan::linux_monitor::Monitor monitor(socket, categories, std::filesystem::absolute(recording));
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < until && !monitor.snapshot()->finished) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        monitor.stop();
        while (!monitor.snapshot()->finished) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto result = monitor.snapshot();
        if (!result->saved) { std::fprintf(stderr, "%s\n", result->error.c_str()); return 1; }
        std::printf("Saved %s (%llu events)\n", recording.c_str(), static_cast<unsigned long long>(result->total));
        return 0;
    }
    if (archive.empty()) {
        usage();
        return 2;
    }

    try {
        std::uint64_t count = 0;
        const auto result = titan::replay_archive(
            titan::widen_utf8(archive.string()),
            [&](const titan::Event&) { ++count; },
            std::stop_token{});
        std::printf("events=%llu malformed=%llu lost=%llu buffers_lost=%llu\n",
                    static_cast<unsigned long long>(count),
                    static_cast<unsigned long long>(result.malformed),
                    static_cast<unsigned long long>(result.events_lost),
                    static_cast<unsigned long long>(result.buffers_lost));
        if (stats) {
            std::printf("clock_frequency=%lld origin=%lld processors=%u\n",
                        static_cast<long long>(result.clock_frequency),
                        static_cast<long long>(result.origin),
                        result.logical_processors);
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Titan Monitor: %s\n", error.what());
        return 1;
    }
}
