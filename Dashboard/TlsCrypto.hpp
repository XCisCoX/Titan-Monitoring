#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace titan::dashboard {

using Bytes = std::span<const std::uint8_t>;

enum class TlsVersion { tls12, tls13 };
enum class Hash { sha256, sha384 };

struct Suite {
    TlsVersion version;
    std::uint8_t key_length;
    Hash hash;
    bool operator==(const Suite&) const = default;
};

class TlsKey {
public:
    TlsKey(const TlsKey&) = delete;
    TlsKey& operator=(const TlsKey&) = delete;
    TlsKey(TlsKey&&) noexcept;
    TlsKey& operator=(TlsKey&&) noexcept;
    ~TlsKey();

private:
    explicit TlsKey(Suite suite) noexcept : suite_(suite) {}
    void clear() noexcept;
    bool initialize(Bytes key, Bytes iv, Bytes traffic_secret = {}) noexcept;

    Suite suite_;
    void* handle_{};
    std::array<std::uint8_t, 12> iv_{};
    std::array<std::uint8_t, 48> traffic_secret_{};

    friend std::optional<TlsKey> derive_tls13(Suite, Bytes);
    friend std::optional<std::array<TlsKey, 2>> derive_tls12(Suite, Bytes, Bytes, Bytes);
    friend std::optional<TlsKey> next_tls13_key(const Suite&, const TlsKey&);
    friend std::optional<std::vector<std::uint8_t>> decrypt_record(
        const Suite&, const TlsKey&, std::uint64_t, Bytes, Bytes, std::uint8_t*);
};

std::optional<Suite> tls_suite(std::uint16_t code);
std::optional<TlsKey> derive_tls13(Suite suite, Bytes traffic_secret);

// Order is client write key, server write key.
std::optional<std::array<TlsKey, 2>> derive_tls12(
    Suite suite, Bytes master_secret, Bytes client_random, Bytes server_random);

// The next key starts with record sequence number zero.
std::optional<TlsKey> next_tls13_key(const Suite& suite, const TlsKey& current);

// Provide the exact five-byte wire header and ciphertext fragment, including the authentication tag.
// In TLS 1.2 the fragment begins with the explicit nonce. TLS 1.3 returns content without padding.
std::optional<std::vector<std::uint8_t>> decrypt_record(
    const Suite& suite, const TlsKey& key, std::uint64_t sequence, Bytes header,
    Bytes encrypted_body, std::uint8_t* content_type = nullptr);

}
