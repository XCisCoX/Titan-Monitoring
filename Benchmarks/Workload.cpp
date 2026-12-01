#include "SDK/TitanInstrumentation.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) {
        std::cerr << "Usage: TitanBenchmark new-scratch-file\n";
        return 2;
    }
    const HANDLE file = CreateFileW(argv[1], GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::cerr << "CreateFile failed, Windows status " << GetLastError() << '\n';
        return 1;
    }

    using namespace std::chrono;
    std::vector<char> data(1024 * 1024, 'T');
    std::atomic_uint64_t checksum{};
    std::vector<std::jthread> workers;
    const auto start = steady_clock::now();
    for (unsigned i = 0; i < 4; ++i) {
        workers.emplace_back([&, i] {
            TITAN_SCOPE("CPU work");
            auto value = std::uint64_t{i + 1};
            const auto deadline = steady_clock::now() + seconds(2);
            do {
                for (unsigned j = 0; j < 256; ++j) {
                    value ^= value >> 12;
                    value ^= value << 25;
                    value ^= value >> 27;
                }
            } while (steady_clock::now() < deadline);
            checksum.fetch_xor(value, std::memory_order_relaxed);
        });
    }
    DWORD total_write = 0;
    for (unsigned i = 0; i < 16; ++i) {
        TITAN_SCOPE("WriteFile");
        DWORD bytes{};
        if (!WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &bytes, nullptr)) break;
        total_write += bytes;
    }
    const bool flushed = FlushFileBuffers(file) != FALSE;
    const bool positioned = SetFilePointer(file, 0, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER;
    DWORD total_read = 0;
    if (positioned) for (unsigned i = 0; i < 16; ++i) {
        TITAN_SCOPE("ReadFile");
        DWORD bytes{};
        if (!ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &bytes, nullptr)) break;
        total_read += bytes;
    }
    CloseHandle(file);
    workers.clear();
    TITAN_COUNTER("Write bytes", total_write);
    TITAN_COUNTER("Read bytes", total_read);
    std::cout << "pid=" << GetCurrentProcessId() << " workers=4 wrote=" << total_write
              << " read=" << total_read << " checksum=" << checksum.load()
              << " elapsed_ms=" << duration_cast<milliseconds>(steady_clock::now() - start).count() << '\n';
    return flushed && total_write == 16 * data.size() && total_read == total_write ? 0 : 1;
}

