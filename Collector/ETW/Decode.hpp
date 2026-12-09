#pragma once
#include "Collector/Trace.hpp"
#include <evntrace.h>
#include <evntcons.h>

namespace titan {
inline constexpr GUID performance_provider{0xce1dbfb4, 0x137e, 0x4da6,
    {0x87,0xb0,0x3f,0x59,0xaa,0x10,0x2c,0xbc}};

inline constexpr GUID pool_provider{0x0268a8b6,0x74fd,0x4302,{0x9d,0xd0,0x6e,0x8f,0x17,0x95,0xc0,0xcf}};

// Returns false for truncated or invalid records in a recognized schema.
bool decode(EVENT_RECORD&, Event&);
}

