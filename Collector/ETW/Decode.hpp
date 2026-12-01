#pragma once
#include "Collector/Trace.hpp"
#include <evntrace.h>
#include <evntcons.h>

namespace titan {
inline constexpr GUID performance_provider{0xce1dbfb4, 0x137e, 0x4da6,
    {0x87,0xb0,0x3f,0x59,0xaa,0x10,0x2c,0xbc}};

// Returns false for truncated or invalid records in a recognized schema.
bool decode(EVENT_RECORD&, Event&);
}

