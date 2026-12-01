#pragma once
#include "Dashboard/Session.hpp"
#include <memory>
#include <functional>

namespace titan::dashboard {
class NetworkActivity {
public:
    NetworkActivity();
    ~NetworkActivity();
    using Inspect = std::function<void(std::uint32_t, std::int64_t, const std::string&)>;
    void draw(std::shared_ptr<const Snapshot> snapshot, const Inspect& inspect);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

