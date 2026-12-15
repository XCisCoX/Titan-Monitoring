#pragma once
#include "Platform/Linux/Protocol.hpp"
#include <filesystem>
#include <map>
#include <sys/types.h>

namespace titan::linux_monitor {
struct ProcessStat {
    unsigned pid{}, parent{}, threads{};
    std::uint64_t start{}, cpu{}, resident{}, user{}, kernel{};
    std::string name;
    int priority{};
};
bool parse_process_stat(std::string_view text, ProcessStat& result);
struct SampleBatch {
    std::vector<Event> events;
    std::map<unsigned, uid_t> owners;
    unsigned restricted{};
};
class ProcfsSampler {
public:
    explicit ProcfsSampler(std::filesystem::path proc = "/proc", std::filesystem::path sys = "/sys");
    SampleBatch sample(bool threads = false, bool endpoints = true);
    std::int64_t origin() const { return origin_; }
private:
    struct Previous {
        ProcessStat stat;
        uid_t uid{};
        std::uint64_t read{}, write{};
        bool io{};
    };
    std::filesystem::path proc_, sys_;
    std::map<unsigned, Previous> previous_;
    std::int64_t origin_, last_{};
    std::uint64_t total_{}, idle_{}, rx_{}, tx_{}, disk_read_{}, disk_write_{};
    bool network_known_{}, disk_known_{};
};
}
