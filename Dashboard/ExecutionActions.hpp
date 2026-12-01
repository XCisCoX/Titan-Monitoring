#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include "Dashboard/ProcessActions.hpp"

namespace titan::dashboard {

struct ThreadIdentity {
    ProcessIdentity process;
    std::uint32_t tid;
    std::uint64_t creation_time;
    bool operator==(const ThreadIdentity&) const = default;
};

struct ExecutionResult {
    std::uint32_t error{};
    std::size_t affected_threads{};
    std::size_t remaining_owned_increments{};

    [[nodiscard]] explicit operator bool() const noexcept { return error == 0; }
};

[[nodiscard]] std::optional<ProcessIdentity> process_identity(std::uint32_t pid);
[[nodiscard]] std::optional<ThreadIdentity> thread_identity(std::uint32_t pid, std::uint32_t tid);

class ExecutionActions {
public:
    ExecutionActions();
    ~ExecutionActions();
    ExecutionActions(const ExecutionActions&) = delete;
    ExecutionActions& operator=(const ExecutionActions&) = delete;

    [[nodiscard]] ExecutionResult suspend(ProcessIdentity process);
    [[nodiscard]] ExecutionResult suspend(ThreadIdentity thread);
    [[nodiscard]] ExecutionResult resume(ProcessIdentity process);
    [[nodiscard]] ExecutionResult resume(ThreadIdentity thread);
    [[nodiscard]] bool owns_suspend(ProcessIdentity process) const noexcept;
    [[nodiscard]] bool owns_suspend(ThreadIdentity thread) const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
