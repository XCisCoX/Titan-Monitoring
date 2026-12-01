#pragma once
#include "Dashboard/Session.hpp"
#include <memory>

namespace titan::dashboard {
class NetworkActivity {
public:
    NetworkActivity();
    ~NetworkActivity();
    void draw(std::shared_ptr<const Snapshot> snapshot);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

