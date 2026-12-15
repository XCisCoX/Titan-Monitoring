#pragma once
#ifdef _WIN32
#include <windows.h>
#else
#include "Collector/Trace.hpp"
#endif

namespace titan::instrumentation {
inline constexpr GUID provider{0x0dcf92af, 0x4ea2, 0x4fc9, {0xa8,0x6a,0xe9,0xc0,0x23,0xa4,0x4f,0x92}};
}
