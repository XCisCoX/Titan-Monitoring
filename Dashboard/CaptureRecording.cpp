#include "CaptureRecording.hpp"
#include "Shared/DriverForward.hpp"
#include "SDK/TitanInstrumentation.hpp"
#include "Shared/Utf.hpp"
#include <tlhelp32.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <utility>
#include <stdexcept>

namespace titan::dashboard {
void RecordingChannel::push(std::vector<Event> events) {
    std::lock_guard lock(mutex);
    if (closed) return;
    if (pending.size() + events.size() > 65536) {
        Event loss; loss.kind = Kind::loss;
        loss.name = "Dashboard measurement backlog overflow";
        loss.raw = events.empty() ? 0 : events.back().raw;
        loss.value = pending.size(); loss.has_value = true;
        pending.clear(); pending.push_back(std::move(loss));
    }
    pending.insert(pending.end(), std::make_move_iterator(events.begin()), std::make_move_iterator(events.end()));
}
std::vector<Event> RecordingChannel::take() {
    std::lock_guard lock(mutex);
    return std::exchange(pending, {});
}

unsigned CaptureSelection::mask() const noexcept {
    return unsigned(cpu) | (unsigned(scheduler) << 1) | (unsigned(disk) << 2) |
        (unsigned(files) << 3) | (unsigned(network) << 4) | (unsigned(registry) << 5) |
        (unsigned(memory) << 6) | (unsigned(interrupts) << 7) | (unsigned(drivers) << 8) |
        (unsigned(stacks) << 9) | (unsigned(pools) << 10) | (unsigned(packets) << 11);
}
CaptureSelection CaptureSelection::from_mask(unsigned value) noexcept {
    return {bool(value & 1), bool(value & 2), bool(value & 4), bool(value & 8),
        bool(value & 16), bool(value & 32), bool(value & 64), bool(value & 128),
        bool(value & 256), bool(value & 512), bool(value & 1024), bool(value & 2048)};
}
TraceOptions CaptureSelection::trace_options() const {
    TraceOptions options;
    options.mode = TraceOptions::Mode::custom;
    options.custom = {cpu, scheduler, disk, files, network, interrupts, registry, memory};
    options.stack_sampling = stacks && cpu;
    options.pool_tracing = pools;
    options.driver_io = drivers;
    options.buffer_kb = 256;
    options.min_buffers = 32;
    options.max_buffers = 512;
    options.providers.push_back(instrumentation::provider);
    if (drivers) options.providers.push_back(driver_forward_provider);
    return options;
}

namespace {
void pktmon(std::wstring arguments) {
    wchar_t system[32768]{};
    const auto length = GetSystemDirectoryW(system, static_cast<UINT>(std::size(system)));
    if (!length || length >= std::size(system)) throw std::runtime_error("Cannot locate Windows Packet Monitor");
    const auto executable = (std::filesystem::path(system) / L"pktmon.exe").wstring();
    auto command = L"\"" + executable + L"\" " + arguments;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        throw std::runtime_error("Cannot start Windows Packet Monitor (Windows status " +
            std::to_string(GetLastError()) + ")");
    CloseHandle(process.hThread);
    const auto waited = WaitForSingleObject(process.hProcess, 30'000);
    DWORD status = ERROR_TIMEOUT;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &status);
    else {
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 5000);
    }
    CloseHandle(process.hProcess);
    if (status != ERROR_SUCCESS)
        throw std::runtime_error("Packet Monitor failed (status " + std::to_string(status) +
            "). Check administrator access, Windows Packet Monitor availability and other packet captures.");
}
}

PacketRecording::~PacketRecording() {
    try { stop(); } catch (...) {}
    if (mutex_) { ReleaseMutex(mutex_); CloseHandle(mutex_); }
}
void convert_packet_log(const std::filesystem::path& input, const std::filesystem::path& output) {
    if (input.wstring().find(L'"') != std::wstring::npos || output.wstring().find(L'"') != std::wstring::npos)
        throw std::invalid_argument("Invalid packet log path");
    pktmon(L"etl2pcap \"" + input.wstring() + L"\" --out \"" + output.wstring() + L"\"");
}
void PacketRecording::start(const std::filesystem::path& recording) {
    mutex_ = CreateMutexW(nullptr, FALSE, L"Global\\TITAN-PacketRecording");
    if (!mutex_) throw std::runtime_error("Cannot acquire packet capture ownership");
    const auto wait = WaitForSingleObject(mutex_, 0);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        CloseHandle(mutex_); mutex_ = nullptr;
        throw std::runtime_error("Another TITAN packet recording is active");
    }
    directory_ = recording;
    directory_ += L".packets";
    if (!std::filesystem::create_directory(directory_))
        throw std::runtime_error("Packet staging folder already exists");
    const auto path = (directory_ / L"packets.etl").wstring();
    pktmon(L"start --capture --comp all --pkt-size 0 --file-size 256 --log-mode multi-file --file-name \"" + path + L"\"");
    running_ = true;
}
void PacketRecording::stop() {
    if (!running_) return;
    pktmon(L"stop");
    running_ = false;
}
unsigned PacketRecording::embed(ArchiveWriter& writer) {
    for (const auto& entry : std::filesystem::directory_iterator(directory_))
        if (entry.is_regular_file() && entry.path().extension() == L".etl") files_.push_back(entry.path());
    std::sort(files_.begin(), files_.end());
    if (files_.empty()) throw std::runtime_error("Packet Monitor produced no ETL files; packet staging files were retained");
    for (const auto& file : files_) writer.attach_file(file.filename().string(), file.wstring());
    return static_cast<unsigned>(files_.size());
}
void PacketRecording::cleanup() noexcept {
    std::error_code error;
    for (const auto& file : files_) std::filesystem::remove(file, error);
    if (!directory_.empty()) std::filesystem::remove(directory_, error);
}

void CpuUsageRecording::start() {
    worker_ = std::jthread([this](std::stop_token stop) {
        try {
            const auto ticks = [](FILETIME value) {
                return (std::uint64_t(value.dwHighDateTime) << 32) | value.dwLowDateTime;
            };
            struct ProcessTime { std::uint64_t creation{}, cpu{}; };
            std::map<DWORD, ProcessTime> previous;
            std::uint64_t previous_total{}, previous_idle{};
            LARGE_INTEGER previous_qpc{}, frequency{};
            QueryPerformanceFrequency(&frequency);
            const auto processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
            std::mutex wait_mutex;
            std::condition_variable_any wake;
            while (!stop.stop_requested()) {
                LARGE_INTEGER now{}; QueryPerformanceCounter(&now);
                std::vector<Event> readings;
                const auto add = [&](DWORD pid, double percent, std::string name, std::uint64_t creation = 0) {
                    Event event;
                    event.kind = Kind::custom;
                    event.provider = instrumentation::provider;
                    event.id = 100;
                    event.pid = pid;
                    event.raw = now.QuadPart;
                    event.has_value = true;
                    event.value = static_cast<std::uint64_t>(std::clamp(percent, 0., 100.) * 1000.);
                    event.source_sequence = creation;
                    event.name = std::move(name);
                    readings.push_back(std::move(event));
                };
                FILETIME idle{}, kernel{}, user{};
                if (GetSystemTimes(&idle, &kernel, &user)) {
                    const auto total = ticks(kernel) + ticks(user), idle_ticks = ticks(idle);
                    if (previous_total && total > previous_total && idle_ticks >= previous_idle)
                        add(unknown_id, 100. * (1. - double(idle_ticks - previous_idle) / double(total - previous_total)),
                            "System CPU usage (% x 1000)");
                    previous_total = total; previous_idle = idle_ticks;
                }
                std::map<DWORD, ProcessTime> current;
                const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
                if (snapshot != INVALID_HANDLE_VALUE) {
                    PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
                    for (BOOL have = Process32FirstW(snapshot, &entry); have; have = Process32NextW(snapshot, &entry)) {
                        const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
                        if (!process) continue;
                        FILETIME created{}, exited{}, process_kernel{}, process_user{};
                        const bool read = GetProcessTimes(process, &created, &exited, &process_kernel, &process_user);
                        CloseHandle(process);
                        if (!read) continue;
                        const ProcessTime value{ticks(created), ticks(process_kernel) + ticks(process_user)};
                        current[entry.th32ProcessID] = value;
                        const auto before = previous.find(entry.th32ProcessID);
                        if (before == previous.end() || before->second.creation != value.creation ||
                            value.cpu < before->second.cpu || !processors || now.QuadPart <= previous_qpc.QuadPart) continue;
                        const auto elapsed = double(now.QuadPart - previous_qpc.QuadPart) / double(frequency.QuadPart);
                        add(entry.th32ProcessID, double(value.cpu - before->second.cpu) / (100'000. * elapsed * processors),
                            "Process CPU usage (% x 1000): " + utf8(entry.szExeFile), value.creation);
                    }
                    CloseHandle(snapshot);
                }
                previous = std::move(current);
                previous_qpc = now;
                {
                    std::lock_guard lock(mutex_);
                    if (pending_.size() + readings.size() > 65536) {
                        Event loss; loss.kind = Kind::loss; loss.raw = now.QuadPart;
                        loss.has_value = true; loss.value = pending_.size();
                        loss.name = "CPU usage polling backlog overflow";
                        pending_.clear(); pending_.push_back(std::move(loss));
                    }
                    pending_.insert(pending_.end(), std::make_move_iterator(readings.begin()), std::make_move_iterator(readings.end()));
                }
                std::unique_lock lock(wait_mutex);
                wake.wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
            }
        } catch (...) {
            // Report unavailable sampling without terminating the ETW recording.
            std::lock_guard lock(mutex_);
            Event event; event.kind = Kind::custom; event.provider = instrumentation::provider;
            LARGE_INTEGER now{}; QueryPerformanceCounter(&now); event.raw = now.QuadPart;
            event.name = "CPU usage polling stopped unexpectedly; ETW CPU samples continue";
            pending_.push_back(std::move(event));
        }
    });
}
void CpuUsageRecording::stop() {
    if (worker_.joinable()) { worker_.request_stop(); worker_.join(); }
}
std::vector<Event> CpuUsageRecording::take() {
    std::lock_guard lock(mutex_);
    return std::exchange(pending_, {});
}
}
