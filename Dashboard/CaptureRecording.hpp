#pragma once

#include "Collector/Trace.hpp"
#include "StorageEngine/Archive.hpp"
#include <filesystem>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace titan::dashboard {

struct CaptureSelection {
    bool cpu{true}, scheduler{true}, disk{true}, files{true}, network{true};
    bool registry{true}, memory{true}, interrupts{true}, drivers{true};
    bool stacks{}, pools{}, packets{};
    unsigned mask() const noexcept;
    static CaptureSelection from_mask(unsigned mask) noexcept;
    TraceOptions trace_options() const;
    bool valid() const noexcept { return (mask() & 0x1ffu) != 0 || pools || packets; }
    static constexpr unsigned all = 0xfffu;
};

struct RecordingOptions {
    std::wstring path;
    bool packets{};
    unsigned selection{};
};
void convert_packet_log(const std::filesystem::path& input, const std::filesystem::path& output);

struct RecordingChannel {
    explicit RecordingChannel(unsigned mask) : categories(mask) {}
    const unsigned categories;
    std::atomic_bool closed{};
    std::mutex mutex;
    std::vector<Event> pending;
    void push(std::vector<Event> events);
    std::vector<Event> take();
};

// Owns only a Packet Monitor session successfully started by this instance.
// Temporary ETLs survive failures; remove them only after the archive commits.
class PacketRecording {
public:
    ~PacketRecording();
    void start(const std::filesystem::path& recording);
    void stop();
    unsigned embed(ArchiveWriter& writer);
    void cleanup() noexcept;
private:
    bool running_{};
    HANDLE mutex_{};
    std::filesystem::path directory_;
    std::vector<std::filesystem::path> files_;
};

class CpuUsageRecording {
public:
    void start();
    void stop();
    std::vector<Event> take();
private:
    std::mutex mutex_;
    std::vector<Event> pending_;
    std::jthread worker_;
};

}
