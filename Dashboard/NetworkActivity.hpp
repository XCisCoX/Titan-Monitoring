#pragma once
#include "Dashboard/Session.hpp"
#include "Dashboard/ProcessActions.hpp"
#include <memory>
#include <functional>
#include <optional>

namespace titan::dashboard {
struct ProcessNetworkScope {
    ProcessIdentity identity;
    std::int64_t first_observed;
    bool operator==(const ProcessNetworkScope&) const = default;
};

class NetworkActivity {
public:
    NetworkActivity();
    ~NetworkActivity();
    using Inspect = std::function<void(std::uint32_t, std::int64_t, const std::string&)>;
    void draw(std::shared_ptr<const Snapshot> snapshot, const Inspect& inspect,
              std::optional<ProcessNetworkScope> process = {});

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

