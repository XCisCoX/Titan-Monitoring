#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace titan {
struct Symbol {
    std::string name;
    std::uint64_t displacement{};
    bool export_only{};
};

class Symbols {
public:
    explicit Symbols(const std::wstring& directory);
    ~Symbols();
    Symbols(const Symbols&) = delete;
    Symbols& operator=(const Symbols&) = delete;
    std::optional<Symbol> resolve(std::string_view trace_path, std::uint32_t image_stamp,
                                  std::uint64_t image_size, std::uint64_t rva);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

