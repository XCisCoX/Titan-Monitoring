#pragma once
#include "Collector/Trace.hpp"
#include <memory>

namespace titan {
class LivePipe {
public:
    LivePipe();
    ~LivePipe();
    void publish(const Event&, const TraceStats&);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

