#include "Dashboard/TlsRecords.hpp"

#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <string_view>
#include <utility>
#include <vector>

namespace titan::dashboard {
namespace {

constexpr std::size_t handshake_limit = 512 * 1024;
constexpr std::size_t display_limit = 64 * 1024;
constexpr std::size_t clear_bytes_limit = 4096;
constexpr std::uint8_t change_cipher = 20, alert = 21, handshake = 22, application = 23;

std::uint16_t be16(Bytes bytes, std::size_t offset) {
    return static_cast<std::uint16_t>((bytes[offset] << 8) | bytes[offset + 1]);
}

std::size_t message_length(Bytes header) {
    return (std::size_t{header[1]} << 16) | (std::size_t{header[2]} << 8) | header[3];
}

struct Record {
    Bytes header, body;
    std::size_t begin, end;
    std::uint8_t type() const { return header[0]; }
};

std::optional<Record> next_record(Bytes stream, std::size_t& offset) {
    if (stream.size() - offset < 5) return {};
    const auto header = stream.subspan(offset, 5);
    const auto size = be16(header, 3);
    if (header[0] < change_cipher || header[0] > 24 || header[1] != 3 || header[2] > 4 ||
        size > 18432 || size > stream.size() - offset - 5) return {};
    const Record result{header, stream.subspan(offset + 5, size), offset, offset + 5 + size};
    offset = result.end;
    return result;
}

class Handshakes {
public:
    template<class Sink>
    bool append(Bytes bytes, Sink&& sink) {
        if (bytes.size() > handshake_limit - pending_.size()) return false;
        pending_.insert(pending_.end(), bytes.begin(), bytes.end());
        std::size_t read{};
        const Bytes messages(pending_);
        while (messages.size() - read >= 4) {
            const auto header = messages.subspan(read, 4);
            const auto size = message_length(header);
            if (size > handshake_limit - 4) return false;
            if (size > messages.size() - read - 4) break;
            sink(header[0], messages.subspan(read + 4, size));
            read += size + 4;
        }
        if (read) pending_.erase(pending_.begin(), pending_.begin() + read);
        return true;
    }

    ~Handshakes() {
        if (!pending_.empty()) SecureZeroMemory(pending_.data(), pending_.size());
    }

private:
    std::vector<std::uint8_t> pending_;
};

struct Hello {
    std::array<std::uint8_t, 32> random{};
    std::uint16_t cipher{};
    bool client{}, server{}, compression{};
};

constexpr std::array<std::uint8_t, 32> retry_random{
    0xcf,0x21,0xad,0x74,0xe5,0x9a,0x61,0x11,0xbe,0x1d,0x8c,0x02,0x1e,0x65,0xb8,0x91,
    0xc2,0xa2,0x11,0x16,0x7a,0xbb,0x8c,0x5e,0x07,0x9e,0x09,0xe2,0xc8,0xa8,0x33,0x9c
};

Hello find_hello(Bytes stream, std::stop_token stop) {
    Hello hello;
    Handshakes handshakes;
    std::size_t offset{};
    while (!stop.stop_requested() && offset < handshake_limit) {
        const auto record = next_record(stream, offset);
        if (!record || record->type() == application) break;
        if (record->type() == change_cipher) {
            if (hello.server) break;
            continue;
        }
        if (record->type() != handshake) continue;
        if (!handshakes.append(record->body, [&](std::uint8_t type, Bytes body) {
            if ((type != 1 && type != 2) || body.size() < 35 || body[0] != 3) return;
            if (type == 1) {
                if (body.size() < 41) return;
                hello.client = true;
                std::ranges::copy(body.subspan(2, 32), hello.random.begin());
                return;
            }
            const std::size_t session_id = body[34];
            if (session_id > 32 || body.size() < 38 + session_id ||
                std::ranges::equal(body.subspan(2, 32), retry_random)) return;
            hello.server = true;
            std::ranges::copy(body.subspan(2, 32), hello.random.begin());
            hello.cipher = be16(body, 35 + session_id);
            hello.compression = body[37 + session_id] != 0;
        })) break;
        if (hello.client || hello.server) break;
    }
    return hello;
}

int digit(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    return -1;
}

bool unhex(std::string_view input, std::span<std::uint8_t> out) {
    if (input.size() != out.size() * 2) return false;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const auto high = digit(input[2 * i]);
        const auto low = digit(input[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return true;
}

struct Secret {
    std::array<std::uint8_t, 48> storage{};
    std::size_t size{};
    Bytes bytes() const { return Bytes(storage).first(size); }
    ~Secret() { SecureZeroMemory(storage.data(), storage.size()); }
};

enum SecretId { master, client_handshake, server_handshake, client_application, server_application, secret_count };

constexpr std::array<std::string_view, secret_count> labels{
    "CLIENT_RANDOM", "CLIENT_HANDSHAKE_TRAFFIC_SECRET", "SERVER_HANDSHAKE_TRAFFIC_SECRET",
    "CLIENT_TRAFFIC_SECRET_0", "SERVER_TRAFFIC_SECRET_0"
};

std::string_view token(std::string_view& line) {
    const auto start = line.find_first_not_of(" \t\r");
    if (start == std::string_view::npos) { line = {}; return {}; }
    line.remove_prefix(start);
    const auto end = line.find_first_of(" \t\r");
    if (end == std::string_view::npos) return std::exchange(line, {});
    const auto value = line.substr(0, end);
    line.remove_prefix(end);
    return value;
}

bool import_keys(Bytes input, Bytes random, std::array<Secret, secret_count>& secrets) {
    if (input.empty()) return true;
    std::string_view remaining(reinterpret_cast<const char*>(input.data()), input.size());
    while (!remaining.empty()) {
        const auto newline = remaining.find('\n');
        auto line = remaining.substr(0, newline);
        if (newline == std::string_view::npos) remaining = {};
        else remaining.remove_prefix(newline + 1);
        const auto label = token(line);
        const auto name = std::ranges::find(labels, label);
        if (name == labels.end()) continue;
        std::array<std::uint8_t, 32> logged_random{};
        if (!unhex(token(line), logged_random) || !std::ranges::equal(random, logged_random)) continue;
        auto& current = secrets[static_cast<std::size_t>(name - labels.begin())];
        Secret incoming;
        const auto value = token(line);
        if (value.size() != 64 && value.size() != 96) continue;
        incoming.size = value.size() / 2;
        if (!unhex(value, std::span(incoming.storage).first(incoming.size))) continue;
        if (current.size && !std::ranges::equal(current.bytes(), incoming.bytes())) return false;
        current.storage = incoming.storage;
        current.size = incoming.size;
    }
    return true;
}

const char* record_type(std::uint8_t type) {
    switch (type) {
    case change_cipher: return "ChangeCipherSpec";
    case alert: return "Alert";
    case handshake: return "Handshake";
    case application: return "Application data";
    default: return "Other";
    }
}

class SelectedRecords {
public:
    SelectedRecords(TlsDecode& output, std::size_t begin, std::size_t end)
        : output_(output), begin_(begin), end_(end) {}

    bool add(const Record& record, std::uint8_t type, bool protected_record,
             const std::optional<std::vector<std::uint8_t>>& clear = {}) {
        if (record.begin >= end_ || record.end <= begin_) return true;
        matched_ = true;
        if (output_.text.size() >= display_limit) { output_.truncated = true; return false; }
        char title[200]{};
        std::snprintf(title, sizeof(title), "\n%s  |  TCP offset %zu  |  %zu record bytes\n",
            record_type(type), record.begin, record.body.size());
        output_.text += title;
        if (clear) {
            ++output_.authenticated_records;
            if (type == application) output_.application_bytes += clear->size();
            output_.text += "Authenticated TLS plaintext\n";
            output_.text += packet_hex(*clear, clear_bytes_limit);
            output_.truncated |= clear->size() > clear_bytes_limit;
        } else if (protected_record) {
            output_.text += "Encrypted record. A matching key and complete TCP data are required.\n";
        } else {
            output_.text += "Unencrypted TLS record\n";
            output_.text += packet_hex(record.body, clear_bytes_limit);
            output_.truncated |= record.body.size() > clear_bytes_limit;
        }
        return true;
    }

    bool matched() const { return matched_; }

private:
    TlsDecode& output_;
    std::size_t begin_, end_;
    bool matched_{};
};

struct ClearOnExit {
    std::optional<std::vector<std::uint8_t>>& data;
    ~ClearOnExit() { if (data && !data->empty()) SecureZeroMemory(data->data(), data->size()); }
};

void tls12_records(Bytes stream, const Suite& suite, const TlsKey* key, std::size_t end,
                   SelectedRecords& selected, std::stop_token stop) {
    bool encrypted{};
    std::uint64_t sequence{};
    std::size_t offset{};
    while (offset < end && !stop.stop_requested()) {
        const auto record = next_record(stream, offset);
        if (!record) break;
        auto clear = encrypted && key ? decrypt_record(suite, *key, sequence, record->header, record->body) : std::nullopt;
        const ClearOnExit wipe{clear};
        if (!selected.add(*record, record->type(), encrypted || record->type() == application, clear)) break;
        if (encrypted) ++sequence;
        else if (record->type() == change_cipher && record->body.size() == 1 && record->body[0] == 1) encrypted = true;
    }
}

void tls13_records(Bytes stream, const Suite& suite, const Secret& handshake_secret, const Secret& app_secret,
                   std::size_t end, SelectedRecords& selected, std::stop_token stop) {
    auto handshake_key = derive_tls13(suite, handshake_secret.bytes());
    auto app_key = derive_tls13(suite, app_secret.bytes());
    bool seen_app{};
    bool rejected_update{};
    std::uint64_t handshake_sequence{}, app_sequence{};
    std::size_t offset{};
    Handshakes post_handshake;
    while (offset < end && !stop.stop_requested()) {
        const auto record = next_record(stream, offset);
        if (!record) break;
        if (record->type() != application) {
            if (!selected.add(*record, record->type(), false)) break;
            continue;
        }
        std::uint8_t type = application;
        std::optional<std::vector<std::uint8_t>> clear;
        const ClearOnExit wipe{clear};
        if (!seen_app && handshake_key) {
            clear = decrypt_record(suite, *handshake_key, handshake_sequence, record->header, record->body, &type);
            if (clear) ++handshake_sequence;
        }
        if (!clear && app_key && !rejected_update) {
            clear = decrypt_record(suite, *app_key, app_sequence, record->header, record->body, &type);
            if (clear) seen_app = true;
            if (seen_app) ++app_sequence;
        }
        if (!selected.add(*record, type, true, clear)) break;
        if (clear && seen_app && type == handshake) {
            bool update{};
            if (!post_handshake.append(*clear, [&](std::uint8_t id, Bytes body) {
                update |= id == 24 && body.size() == 1 && body[0] <= 1;
            })) rejected_update = true;
            if (update && app_key) {
                app_key = next_tls13_key(suite, *app_key);
                app_sequence = 0;
            }
        }
    }
}

}

std::string packet_hex(Bytes data, std::size_t limit) {
    data = data.first(std::min(data.size(), limit));
    std::string text;
    text.reserve(data.size() * 6);
    for (std::size_t offset = 0; offset < data.size(); offset += 16) {
        char number[16]{};
        std::snprintf(number, sizeof(number), "%04zX  ", offset);
        text += number;
        const auto count = std::min<std::size_t>(16, data.size() - offset);
        for (const auto value : data.subspan(offset, count)) {
            std::snprintf(number, sizeof(number), "%02X ", static_cast<unsigned>(value));
            text += number;
        }
        text.append(3 * (16 - count), ' ');
        text += "  ";
        for (const auto byte : data.subspan(offset, count))
            text += byte >= 32 && byte < 127 ? static_cast<char>(byte) : '.';
        text += '\n';
    }
    return text;
}

TlsDecode decode_tls_records(const std::array<Bytes, 2>& streams, unsigned direction, std::size_t begin,
                             std::size_t end, Bytes external_log, Bytes embedded_log, std::stop_token stop) {
    TlsDecode result;
    if (direction > 1 || begin >= end || end > streams[direction].size()) return result;
    const Hello hellos[]{find_hello(streams[0], stop), find_hello(streams[1], stop)};
    const unsigned client = hellos[0].client ? 0 : 1;
    const unsigned server = client ^ 1;
    if (!hellos[client].client || !hellos[server].server) {
        result.diagnostic = "TLS decryption requires a TCP stream containing the ClientHello and ServerHello.";
        return result;
    }
    const auto suite = tls_suite(hellos[server].cipher);
    if (!suite || hellos[server].compression) {
        char message[120]{};
        std::snprintf(message, sizeof(message), "TLS cipher suite 0x%04X or its compression mode is unsupported.",
                      static_cast<unsigned>(hellos[server].cipher));
        result.diagnostic = message;
        return result;
    }
    std::array<Secret, secret_count> secrets;
    if (!import_keys(external_log, hellos[client].random, secrets) ||
        !import_keys(embedded_log, hellos[client].random, secrets)) {
        result.diagnostic = "Conflicting TLS session keys were supplied for this connection.";
        return result;
    }
    char title[90]{};
    std::snprintf(title, sizeof(title), "TLS %s  |  AES-%u-GCM  |  %s\n",
        suite->version == TlsVersion::tls13 ? "1.3" : "1.2", static_cast<unsigned>(suite->key_length) * 8,
        direction == client ? "Client to server" : "Server to client");
    result.text = title;
    SelectedRecords selected(result, begin, end);
    bool has_key{};
    if (suite->version == TlsVersion::tls12) {
        const auto keys = derive_tls12(*suite, secrets[master].bytes(), hellos[client].random, hellos[server].random);
        has_key = keys.has_value();
        tls12_records(streams[direction], *suite, keys ? &(*keys)[direction == client ? 0 : 1] : nullptr,
                      end, selected, stop);
    } else {
        const auto& handshake_key = secrets[direction == client ? client_handshake : server_handshake];
        const auto& app_key = secrets[direction == client ? client_application : server_application];
        has_key = handshake_key.size || app_key.size;
        tls13_records(streams[direction], *suite, handshake_key, app_key, end, selected, stop);
    }
    if (!selected.matched()) result.diagnostic = "No complete TLS record could be reassembled for this frame.";
    else if (!result.authenticated_records && !has_key)
        result.diagnostic = "Choose a TLS key log containing session secrets for this connection.";
    return result;
}

}
