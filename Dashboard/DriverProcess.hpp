#pragma once

#include "Dashboard/ProcessActions.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace titan::dashboard {

struct DriverProcess {
    std::uint32_t pid{};
    std::uint32_t parent_pid{};
    std::uint64_t creation{};
    std::uint64_t kernel_time{};
    std::uint64_t user_time{};
    std::uint64_t read_bytes{};
    std::uint64_t write_bytes{};
    std::uint64_t other_bytes{};
    std::uint64_t working_set{};
    std::uint64_t private_bytes{};
    std::uint64_t virtual_bytes{};
    std::uint32_t thread_count{};
    std::uint32_t handle_count{};
    std::uint32_t session_id{};
    std::uint32_t protection{};
    std::uint32_t flags{};
    std::wstring name;
    std::wstring path;
    bool protected_process() const noexcept { return (flags & 1u) != 0; }
    bool ppl() const noexcept { return (flags & 2u) != 0; }
};

struct DriverNetwork {
    std::uint32_t pid{};
    std::uint64_t incoming{};
    std::uint64_t outgoing{};
};

struct DriverThread {
    std::uint32_t pid{};
    std::uint32_t tid{};
    std::uint64_t creation{};
    std::uint64_t kernel_time{};
    std::uint64_t user_time{};
    std::uint32_t state{};
    std::uint32_t wait_reason{};
    std::int32_t priority{};
    std::int32_t base_priority{};
    std::uint32_t context_switches{};
};

bool read_process_snapshot(std::vector<DriverProcess>& processes, DWORD& error) noexcept;
bool read_thread_snapshot(std::uint32_t pid, std::vector<DriverThread>& threads, DWORD& error) noexcept;
bool read_network_snapshot(std::vector<DriverNetwork>& network, DWORD& error) noexcept;
bool driver_process_action(ProcessIdentity identity, std::uint32_t action, std::uint32_t tid,
                           DWORD& error) noexcept;

}
