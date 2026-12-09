#include "Collector/ETW/HardwareSources.hpp"
#include "Shared/Utf.hpp"
#include <evntrace.h>
#include <cstring>

namespace titan {
DWORD query_hardware_sources(std::vector<HardwareSource>& result) {
    result.clear();
    ULONG required{};
    auto status = TraceQueryInformation(0, TraceProfileSourceListInfo, nullptr, 0, &required);
    if (status != ERROR_INSUFFICIENT_BUFFER && status != ERROR_MORE_DATA) return status;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        // PROFILE_SOURCE_INFO from evntrace.h. Some Windows toolchains omit this type.
        struct Prefix { ULONG next, source, minimum, maximum; ULONG64 reserved; };
        if (required < sizeof(Prefix) || required > 1024 * 1024) return ERROR_INVALID_DATA;
        std::vector<unsigned char> data(required);
        status = TraceQueryInformation(0, TraceProfileSourceListInfo, data.data(), required, &required);
        if (status == ERROR_INSUFFICIENT_BUFFER || status == ERROR_MORE_DATA) continue;
        if (status != ERROR_SUCCESS) return status;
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
