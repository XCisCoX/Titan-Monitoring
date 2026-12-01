#pragma once
#include "Shared/TitanDriver.h"
#include <windows.h>
#include <evntprov.h>

namespace titan {
inline constexpr GUID driver_forward_provider{0x9ca85fba,0xb156,0x4ff1,{0xb7,0xf5,0x59,0x7d,0x36,0xa7,0x4f,0xb8}};
inline constexpr EVENT_DESCRIPTOR driver_forward_descriptor{1, 1, 0, 4, 0, 0, 1};

inline bool valid_driver_event(const TITAN_DRIVER_EVENT& event) {
    return event.kind >= TITAN_DRIVER_PROCESS_CREATE && event.kind <= TITAN_DRIVER_REGISTRY_POST &&
        event.name_chars <= TITAN_DRIVER_NAME_CHARS && event.reserved == 0;
}
}

