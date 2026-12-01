#include "StorageEngine/Archive.hpp"
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    try {
        titan::ArchiveWriter output(argv[1], 4 * 1024 * 1024, false);
        titan::Event event;
        event.kind = titan::Kind::custom;
        event.name = "archive durability test";
        for (std::uint64_t i = 0; i < 6000; ++i) {
            event.raw = static_cast<std::int64_t>(i);
            event.seconds = static_cast<double>(i) / 1000;
            output.append(event);
        }
        // Exiting without unwinding leaves the last in-memory block unsealed.
        ExitProcess(61);
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}

