#pragma once

#include "Dashboard/TlsCrypto.hpp"

#include <array>
#include <cstddef>
#include <stop_token>
#include <string>

namespace titan::dashboard {

struct TlsDecode {
    std::string text, diagnostic;
    std::size_t authenticated_records{}, application_bytes{};
    bool truncated{};
};

TlsDecode decode_tls_records(const std::array<Bytes, 2>& streams, unsigned selected_direction,
                             std::size_t begin, std::size_t end, Bytes external_log, Bytes embedded_log,
                             std::stop_token stop);

std::string packet_hex(Bytes data, std::size_t limit);

}
