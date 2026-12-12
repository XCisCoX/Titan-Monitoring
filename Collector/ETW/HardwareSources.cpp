#include "Collector/ETW/HardwareSources.hpp"
#include "Shared/Utf.hpp"
#include <evntrace.h>
#include <cstring>

namespace titan {
std::uint32_t query_time_profile_interval() noexcept {
    // TRACE_PROFILE_INTERVAL. The time profile source uses 100 ns units.
    struct ProfileInterval { ULONG source, interval; } value{};
    ULONG length{};
    if (TraceQueryInformation(0, TraceSampledProfileIntervalInfo, &value, sizeof(value), &length) !=
        ERROR_SUCCESS || length < sizeof(value) || value.source != 0 || value.interval > 10'000'000) return 0;
    return value.interval;
}

DWORD query_hardware_sources(std::vector<HardwareSource>& result) {
    result.clear();
    ULONG capacity = 64 * 1024;
    ULONG status = ERROR_GEN_FAILURE;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        // PROFILE_SOURCE_INFO from evntrace.h. Some Windows toolchains omit this type.
        struct Prefix { ULONG next, source, minimum, maximum; ULONG64 reserved; };
        std::vector<unsigned char> data(capacity);
        ULONG required{};
        status = TraceQueryInformation(0, TraceProfileSourceListInfo, data.data(), capacity, &required);
        if ((status == ERROR_INSUFFICIENT_BUFFER || status == ERROR_MORE_DATA || status == ERROR_BAD_LENGTH) &&
            required > capacity && required <= 1024 * 1024) {
            capacity = required;
            continue;
        }
        if (status != ERROR_SUCCESS) return status;
        if (!required) return ERROR_SUCCESS;
        if (required > data.size()) return ERROR_INVALID_DATA;
        std::vector<HardwareSource> decoded;
        std::size_t offset{};
        while (required - offset >= sizeof(Prefix) + sizeof(wchar_t) && decoded.size() < 4096) {
            Prefix row{};
            std::memcpy(&row, data.data() + offset, sizeof(row));
            const auto length = row.next ? row.next : required - offset;
            if (length < sizeof(row) + sizeof(wchar_t) || length > required - offset) return ERROR_INVALID_DATA;
            std::wstring name;
            bool terminated{};
            for (std::size_t i = sizeof(row); i + sizeof(wchar_t) <= length && name.size() < 1024; i += sizeof(wchar_t)) {
                wchar_t ch{};
                std::memcpy(&ch, data.data() + offset + i, sizeof(ch));
                if (!ch) { terminated = true; break; }
                name.push_back(ch);
            }
            if (!terminated) return ERROR_INVALID_DATA;
            if (row.source) decoded.push_back({row.source, row.minimum, row.maximum, utf8(name)});
            if (!row.next) { result = std::move(decoded); return ERROR_SUCCESS; }
            offset += row.next;
        }
        return ERROR_INVALID_DATA;
    }
    return status;
}
}
