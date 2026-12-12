#include <windows.h>
#include <winioctl.h>
#include <charconv>
#include <chrono>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {
constexpr DWORD run = CTL_CODE(0x8006, 0x800, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr DWORD release = CTL_CODE(0x8006, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA);
struct Device {
    HANDLE value;
    ~Device() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

int failure(const char* operation) {
    std::cerr << operation << " returned Windows status " << GetLastError() << '\n';
    return 1;
}
}

int main(int argc, char** argv) {
    unsigned runs = 1, interval = 0;
    const auto parse = [](std::string_view text, unsigned& result) {
        const auto last = text.data() + text.size();
        const auto converted = std::from_chars(text.data(), last, result);
        return converted.ec == std::errc{} && converted.ptr == last;
    };
    const bool release_only = argc == 2 && std::string_view(argv[1]) == "--release";
    if (!release_only && (argc > 3 || (argc > 1 && (!parse(argv[1], runs) || !runs || runs > 100)) ||
        (argc > 2 && (!parse(argv[2], interval) || interval > 60000)))) {
        std::cerr << "Usage: TitanDriverWorkload [runs, 1–100 [interval-ms, 0–60000]] | --release\n";
        return 2;
    }
    Device device{CreateFileW(L"\\\\.\\TitanWorkload", GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (device.value == INVALID_HANDLE_VALUE) return failure("CreateFileW");
    const auto start = std::chrono::steady_clock::now();
    for (unsigned index = 0; index < runs; ++index) {
        DWORD written{};
        if (!DeviceIoControl(device.value, release_only ? release : run, nullptr, 0, nullptr, 0, &written, nullptr))
            return failure("DeviceIoControl");
        if (index + 1 < runs && interval) std::this_thread::sleep_for(std::chrono::milliseconds(interval));
    }
    const auto total = std::chrono::steady_clock::now() - start;
    std::cout << (release_only ? "released retained test allocations" : "completed test workload")
              << " runs=" << runs << " wall_ms=" << std::chrono::duration<double, std::milli>(total).count() << '\n';
}
