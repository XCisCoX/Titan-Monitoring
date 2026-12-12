#pragma once
#include "Collector/Trace.hpp"
#include <memory>

namespace titan {
class LivePipe {
public:
    LivePipe();
    ~LivePipe();
    void publish(const Event&, const TraceStats&);
    void submit_modules(std::int64_t raw, std::vector<Event> modules);
    bool take_inventory_request();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

