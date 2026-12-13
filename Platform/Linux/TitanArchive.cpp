#include "StorageEngine/Archive.hpp"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>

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
        "\n"
        "The Linux build is the portable archive/replay core. The Windows\n"
        "dashboard, service, ETW collector, and kernel driver are not built here.");
}

}

int main(int argc, char** argv) {
    std::filesystem::path archive;
    bool stats = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);
        if (argument == "--version") {
            std::printf("Titan Monitor %s (Linux archive CLI)\n", TITAN_VERSION);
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
        std::fprintf(stderr, "Unknown option: %s\n", argv[i]);
        return 2;
    }

    if (archive.empty()) {
        usage();
        return 2;
    }

    try {
        std::uint64_t count = 0;
        const auto result = titan::replay_archive(
            archive.wstring(),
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
