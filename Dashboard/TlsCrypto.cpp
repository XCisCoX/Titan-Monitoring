#include "Dashboard/TlsCrypto.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <string_view>
#include <utility>

namespace titan::dashboard {
namespace {

constexpr std::size_t tls12_iv_size = 4;
constexpr std::size_t tls12_explicit_size = 8;
constexpr std::size_t tls13_iv_size = 12;
constexpr std::size_t tag_size = 16;
constexpr std::size_t max_plaintext = 1u << 14;
constexpr std::size_t max_key_size = 32;
constexpr std::size_t max_hash_size = 48;

using MutableBytes = std::span<std::uint8_t>;

template <std::size_t Size>
struct Secret {
    std::array<std::uint8_t, Size> bytes{};
    ~Secret() { SecureZeroMemory(bytes.data(), bytes.size()); }
    Secret() = default;
    Secret(const Secret&) = delete;
    Secret& operator=(const Secret&) = delete;
};

class Algorithm {
public:
    Algorithm(LPCWSTR name, ULONG flags, bool gcm = false) noexcept {
        BCRYPT_ALG_HANDLE handle{};
        if (BCryptOpenAlgorithmProvider(&handle, name, nullptr, flags) < 0) return;
        if (gcm) {
            wchar_t chaining[] = BCRYPT_CHAIN_MODE_GCM;
            if (BCryptSetProperty(handle, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(chaining),
                                  sizeof(chaining), 0) < 0) {
                BCryptCloseAlgorithmProvider(handle, 0);
                return;
            }
        }
        handle_ = handle;
    }

    ~Algorithm() { if (handle_) BCryptCloseAlgorithmProvider(handle_, 0); }
    BCRYPT_ALG_HANDLE get() const noexcept { return handle_; }
    Algorithm(const Algorithm&) = delete;
    Algorithm& operator=(const Algorithm&) = delete;

private:
    BCRYPT_ALG_HANDLE handle_{};
};

std::size_t hash_size(Hash hash) noexcept {
    switch (hash) {
    case Hash::sha256: return 32;
    case Hash::sha384: return 48;
    }
    return 0;
}

bool valid(const Suite& suite) noexcept {
    return (suite.version == TlsVersion::tls12 || suite.version == TlsVersion::tls13) &&
        ((suite.key_length == 16 && suite.hash == Hash::sha256) ||
         (suite.key_length == 32 && suite.hash == Hash::sha384));
}

PUCHAR cng_input(Bytes bytes) noexcept {
    return bytes.empty() ? nullptr : const_cast<PUCHAR>(bytes.data());
}

bool hmac(Hash hash, Bytes key, Bytes input, MutableBytes output) noexcept {
    static const Algorithm sha256(BCRYPT_SHA256_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    static const Algorithm sha384(BCRYPT_SHA384_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    const auto algorithm = hash == Hash::sha256 ? sha256.get() : sha384.get();
    if (!algorithm || output.size() != hash_size(hash)) return false;
    struct HashHandle {
        BCRYPT_HASH_HANDLE value{};
        ~HashHandle() { if (value) BCryptDestroyHash(value); }
    } handle;
    return BCryptCreateHash(algorithm, &handle.value, nullptr, 0,
               cng_input(key), static_cast<ULONG>(key.size()), 0) >= 0 &&
        BCryptHashData(handle.value, cng_input(input), static_cast<ULONG>(input.size()), 0) >= 0 &&
        BCryptFinishHash(handle.value, output.data(), static_cast<ULONG>(output.size()), 0) >= 0;
}

bool tls13_expand_label(Hash hash, Bytes secret, std::string_view label, MutableBytes output) noexcept {
    constexpr std::string_view prefix = "tls13 ";
    std::array<std::uint8_t, 32> input{};
    const auto digest_size = hash_size(hash);
    const auto label_size = prefix.size() + label.size();
    if (!digest_size || secret.size() != digest_size || !output.size() || output.size() > digest_size ||
        label_size > input.size() - 5) return false;
    input[0] = static_cast<std::uint8_t>(output.size() >> 8);
    input[1] = static_cast<std::uint8_t>(output.size());
    input[2] = static_cast<std::uint8_t>(label_size);
    std::copy(prefix.begin(), prefix.end(), input.begin() + 3);
    std::copy(label.begin(), label.end(), input.begin() + 3 + prefix.size());
    // The context is empty. The final byte is the single HKDF-Expand block counter.
    input[4 + label_size] = 1;
    Secret<max_hash_size> digest;
    if (!hmac(hash, secret, Bytes(input).first(5 + label_size), MutableBytes(digest.bytes).first(digest_size)))
        return false;
    std::copy_n(digest.bytes.begin(), output.size(), output.begin());
    return true;
}

bool tls12_expand(Hash hash, Bytes master, Bytes client_random, Bytes server_random,
                  MutableBytes output) noexcept {
    constexpr std::string_view label = "key expansion";
    constexpr std::size_t random_size = 32;
    constexpr std::size_t seed_size = label.size() + 2 * random_size;
    const auto digest_size = hash_size(hash);
    std::array<std::uint8_t, seed_size> seed{};
    std::copy(label.begin(), label.end(), seed.begin());
    std::copy(server_random.begin(), server_random.end(), seed.begin() + label.size());
    std::copy(client_random.begin(), client_random.end(), seed.begin() + label.size() + random_size);
    Secret<max_hash_size + seed_size> a_and_seed;
    Secret<max_hash_size> digest;
    auto a = MutableBytes(a_and_seed.bytes).first(digest_size);
    auto block = MutableBytes(digest.bytes).first(digest_size);
    if (!hmac(hash, master, seed, a)) return false;
    std::copy(seed.begin(), seed.end(), a_and_seed.bytes.begin() + digest_size);
    const auto combined = Bytes(a_and_seed.bytes).first(digest_size + seed.size());
    while (!output.empty()) {
        if (!hmac(hash, master, combined, block)) return false;
        const auto count = std::min(output.size(), digest_size);
        std::copy_n(block.begin(), count, output.begin());
        output = output.subspan(count);
        if (!output.empty()) {
            if (!hmac(hash, master, a, block)) return false;
            std::copy(block.begin(), block.end(), a.begin());
        }
    }
    return true;
}

void encode_sequence(std::uint64_t value, std::span<std::uint8_t, 8> out) noexcept {
    for (std::size_t i = out.size(); i > 0; --i) {
        out[i - 1] = static_cast<std::uint8_t>(value);
        value >>= 8;
    }
}

std::size_t record_size(Bytes header) noexcept {
    return (static_cast<std::size_t>(header[3]) << 8) | header[4];
}

}

TlsKey::TlsKey(TlsKey&& other) noexcept : suite_(other.suite_) {
    *this = std::move(other);
}

TlsKey& TlsKey::operator=(TlsKey&& other) noexcept {
    if (this != &other) {
        clear();
        suite_ = other.suite_;
        handle_ = std::exchange(other.handle_, nullptr);
        iv_ = other.iv_;
        traffic_secret_ = other.traffic_secret_;
        other.clear();
    }
    return *this;
}

TlsKey::~TlsKey() { clear(); }

void TlsKey::clear() noexcept {
    if (handle_) BCryptDestroyKey(std::exchange(handle_, nullptr));
    SecureZeroMemory(iv_.data(), iv_.size());
    SecureZeroMemory(traffic_secret_.data(), traffic_secret_.size());
}

bool TlsKey::initialize(Bytes key, Bytes iv, Bytes traffic_secret) noexcept {
    static const Algorithm aes(BCRYPT_AES_ALGORITHM, 0, true);
    if (!aes.get() || BCryptGenerateSymmetricKey(aes.get(), &handle_, nullptr, 0,
            cng_input(key), static_cast<ULONG>(key.size()), 0) < 0) return false;
    std::copy(iv.begin(), iv.end(), iv_.begin());
    std::copy(traffic_secret.begin(), traffic_secret.end(), traffic_secret_.begin());
    return true;
}

std::optional<Suite> tls_suite(std::uint16_t code) {
    switch (code) {
    case 0x1301: return Suite{TlsVersion::tls13, 16, Hash::sha256};
    case 0x1302: return Suite{TlsVersion::tls13, 32, Hash::sha384};
    case 0x009c: case 0x009e: case 0x00a0: case 0x00a2: case 0x00a4: case 0x00a6:
    case 0x00a8: case 0x00aa: case 0x00ac:
    case 0xc02b: case 0xc02d: case 0xc02f: case 0xc031: case 0xd001:
        return Suite{TlsVersion::tls12, 16, Hash::sha256};
    case 0x009d: case 0x009f: case 0x00a1: case 0x00a3: case 0x00a5: case 0x00a7:
    case 0x00a9: case 0x00ab: case 0x00ad:
    case 0xc02c: case 0xc02e: case 0xc030: case 0xc032: case 0xd002:
        return Suite{TlsVersion::tls12, 32, Hash::sha384};
    default: return std::nullopt;
    }
}

std::optional<TlsKey> derive_tls13(Suite suite, Bytes traffic_secret) {
    if (!valid(suite) || suite.version != TlsVersion::tls13 ||
        traffic_secret.size() != hash_size(suite.hash)) return {};
    Secret<max_key_size> key;
    Secret<tls13_iv_size> iv;
    auto key_bytes = MutableBytes(key.bytes).first(suite.key_length);
    if (!tls13_expand_label(suite.hash, traffic_secret, "key", key_bytes) ||
        !tls13_expand_label(suite.hash, traffic_secret, "iv", iv.bytes)) return {};
    TlsKey result(suite);
    if (!result.initialize(key_bytes, iv.bytes, traffic_secret)) return {};
    return result;
}

std::optional<std::array<TlsKey, 2>> derive_tls12(
    Suite suite, Bytes master_secret, Bytes client_random, Bytes server_random) {
    if (!valid(suite) || suite.version != TlsVersion::tls12 || master_secret.size() != 48 ||
        client_random.size() != 32 || server_random.size() != 32) return {};
    const auto key_size = static_cast<std::size_t>(suite.key_length);
    Secret<2 * (max_key_size + tls12_iv_size)> key_block;
    auto material = MutableBytes(key_block.bytes).first(2 * (key_size + tls12_iv_size));
    if (!tls12_expand(suite.hash, master_secret, client_random, server_random, material)) return {};
    std::array<TlsKey, 2> keys{TlsKey(suite), TlsKey(suite)};
    for (std::size_t direction = 0; direction < keys.size(); ++direction) {
        if (!keys[direction].initialize(material.subspan(direction * key_size, key_size),
                material.subspan(2 * key_size + direction * tls12_iv_size, tls12_iv_size))) return {};
    }
    return keys;
}

std::optional<TlsKey> next_tls13_key(const Suite& suite, const TlsKey& current) {
    if (suite.version != TlsVersion::tls13 || !current.handle_ || current.suite_ != suite) return {};
    Secret<max_hash_size> next;
    const auto size = hash_size(suite.hash);
    auto material = MutableBytes(next.bytes).first(size);
    if (!tls13_expand_label(suite.hash, Bytes(current.traffic_secret_).first(size), "traffic upd", material))
        return {};
    return derive_tls13(suite, material);
}

std::optional<std::vector<std::uint8_t>> decrypt_record(
    const Suite& suite, const TlsKey& key, std::uint64_t sequence, Bytes header,
    Bytes encrypted_body, std::uint8_t* content_type) {
    if (!key.handle_ || key.suite_ != suite || header.size() != 5 || header[1] != 3 || header[2] != 3 ||
        encrypted_body.size() != record_size(header)) return {};

    auto nonce = key.iv_;
    std::array<std::uint8_t, 13> aad{};
    std::size_t aad_size{};
    if (suite.version == TlsVersion::tls13) {
        if (header[0] != 23 || encrypted_body.size() <= tag_size ||
            encrypted_body.size() > max_plaintext + 1 + tag_size) return {};
        std::array<std::uint8_t, 8> encoded{};
        encode_sequence(sequence, encoded);
        for (std::size_t index = 0; index < encoded.size(); ++index)
            nonce[tls13_iv_size - encoded.size() + index] ^= encoded[index];
        std::copy(header.begin(), header.end(), aad.begin());
        aad_size = header.size();
    } else {
        if (header[0] < 20 || header[0] > 24 || encrypted_body.size() < tls12_explicit_size + tag_size ||
            encrypted_body.size() > max_plaintext + tls12_explicit_size + tag_size) return {};
        std::copy_n(encrypted_body.begin(), tls12_explicit_size, nonce.begin() + tls12_iv_size);
        encrypted_body = encrypted_body.subspan(tls12_explicit_size);
        encode_sequence(sequence, std::span<std::uint8_t, 8>(aad.data(), 8));
        std::copy_n(header.begin(), 3, aad.begin() + 8);
        const auto plaintext_size = encrypted_body.size() - tag_size;
        aad[11] = static_cast<std::uint8_t>(plaintext_size >> 8);
        aad[12] = static_cast<std::uint8_t>(plaintext_size);
        aad_size = aad.size();
    }

    std::array<std::uint8_t, tag_size> tag{};
    std::copy(encrypted_body.end() - tag_size, encrypted_body.end(), tag.begin());
    const auto ciphertext = encrypted_body.first(encrypted_body.size() - tag_size);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authentication{};
    BCRYPT_INIT_AUTH_MODE_INFO(authentication);
    authentication.pbNonce = nonce.data();
    authentication.cbNonce = static_cast<ULONG>(nonce.size());
    authentication.pbAuthData = aad.data();
    authentication.cbAuthData = static_cast<ULONG>(aad_size);
    authentication.pbTag = tag.data();
    authentication.cbTag = static_cast<ULONG>(tag.size());
    std::vector<std::uint8_t> plaintext(ciphertext.size());
    ULONG written{};
    const auto clear = [&] {
        if (!plaintext.empty()) SecureZeroMemory(plaintext.data(), plaintext.size());
    };
    if (BCryptDecrypt(key.handle_, cng_input(ciphertext), static_cast<ULONG>(ciphertext.size()), &authentication,
            nullptr, 0, plaintext.empty() ? nullptr : plaintext.data(), static_cast<ULONG>(plaintext.size()),
            &written, 0) < 0 || written != plaintext.size()) {
        clear();
        return {};
    }

    auto type = header[0];
    if (suite.version == TlsVersion::tls13) {
        const auto inner_type = std::find_if(plaintext.rbegin(), plaintext.rend(), [](auto value) { return value != 0; });
        if (inner_type == plaintext.rend() || *inner_type < 21 || *inner_type > 23) {
            clear();
            return {};
        }
        type = *inner_type;
        const auto content_size = static_cast<std::size_t>(inner_type.base() - plaintext.begin() - 1);
        SecureZeroMemory(plaintext.data() + content_size, plaintext.size() - content_size);
        plaintext.resize(content_size);
    }
    if (content_type) *content_type = type;
    return plaintext;
}

}
