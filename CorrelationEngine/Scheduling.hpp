#pragma once
#include "Collector/Trace.hpp"
#include "CorrelationEngine/ModuleTracker.hpp"
#include <map>
#include <optional>
#include <unordered_map>

namespace titan {
struct Identity {
    std::uint32_t id{unknown_id};
    std::int64_t start{};
    bool rundown{};
};

struct RunningInterval {
    Identity thread, process;
    std::uint32_t cpu{};
    double begin{}, end{};
    std::uint8_t wait_reason{}, thread_state{};
};

struct Observation {
    std::optional<RunningInterval> running;
    std::optional<double> ready_seconds;
    std::optional<double> instrumented_seconds;
    std::string module;
    std::uint64_t module_size{}, module_rva{};
    std::uint32_t module_stamp{};
    bool kernel_module{};
    bool gap{};
};

class Correlation {
public:
    Observation consume(const Event&);
    [[nodiscard]] std::uint64_t gaps() const noexcept { return gaps_; }
    [[nodiscard]] std::uint32_t process_for_thread(std::uint32_t, std::int64_t) const noexcept;
    [[nodiscard]] const ModuleTracker& kernel_images() const noexcept { return kernel_images_; }

private:
    struct Thread {
        Identity identity, process;
        std::optional<double> ready;
    };
    struct Running {
        Identity thread, process;
        double begin{};
    };
    struct Module {
        std::uint64_t size{};
        double loaded{};
        std::string name;
        std::uint32_t stamp{};
    };
    std::unordered_map<std::uint32_t, Identity> processes_;
    std::unordered_map<std::uint32_t, Thread> threads_;
    std::unordered_map<std::uint32_t, Running> running_;
    std::unordered_map<std::uint32_t, std::map<std::uint64_t, Module>> modules_;
    ModuleTracker kernel_images_;
    struct GuidLess {
        bool operator()(const GUID& left, const GUID& right) const noexcept;
    };
    struct Span {
        double begin;
        std::string name;
        bool ambiguous{};
    };
    std::map<GUID, Span, GuidLess> spans_;
    std::size_t active_modules_{};
    std::uint64_t gaps_{};
};
}

