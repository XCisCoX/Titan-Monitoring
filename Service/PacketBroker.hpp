#pragma once

#include <thread>

namespace titan {

class PacketBroker {
public:
    PacketBroker();
    ~PacketBroker();
    PacketBroker(const PacketBroker&) = delete;
    PacketBroker& operator=(const PacketBroker&) = delete;

private:
    std::jthread worker_;
};

}
