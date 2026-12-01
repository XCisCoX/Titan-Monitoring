#include "Collector/SymbolEngine/Symbols.hpp"
#include "Shared/Utf.hpp"
#include <dbghelp.h>
#include <algorithm>
#include <filesystem>
#include <map>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace titan {
namespace {
std::mutex dbghelp_mutex;

struct Entry {
    std::uint64_t rva;
    std::uint32_t size;
    std::string name;
};

struct SymbolIndex {
    std::uint64_t base{}, image_size{};
    std::size_t count_budget{}, name_budget{}, name_bytes{};
    bool export_only{}, incomplete{};
    std::vector<Entry> entries;
};

BOOL CALLBACK index_symbol(PSYMBOL_INFOW symbol, ULONG size, void* context) {
    auto& index = *static_cast<SymbolIndex*>(context);
    if (symbol->ModBase != index.base || symbol->Address < index.base ||
        symbol->Address - index.base >= index.image_size || !symbol->NameLen || symbol->NameLen > 1024)
        return TRUE;
    try {
        auto source = std::wstring_view(symbol->Name, symbol->NameLen);
        source = source.substr(0, source.find(L'\0'));
        if (source.empty()) return TRUE;
        auto name = utf8(source);
        if (index.entries.size() < index.count_budget && name.size() <= index.name_budget - index.name_bytes) {
            index.name_bytes += name.size();
            index.entries.push_back(Entry{symbol->Address - index.base, size, std::move(name)});
            return TRUE;
        }
    } catch (...) {
    }
    index.incomplete = true;
    return FALSE;
}

struct File {
    HANDLE value{INVALID_HANDLE_VALUE};
    ~File() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

template<class T>
bool read(HANDLE file, T& data) {
    DWORD bytes{};
    return ReadFile(file, &data, sizeof(data), &bytes, nullptr) && bytes == sizeof(data);
}

bool matches_image(HANDLE file, std::uint32_t stamp, std::uint64_t size) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return false;
    IMAGE_DOS_HEADER dos{};
    if (!read(file, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < static_cast<LONG>(sizeof(dos)) ||
        dos.e_lfanew > 1024 * 1024) return false;

    LARGE_INTEGER offset{};
    offset.QuadPart = dos.e_lfanew;
    DWORD signature{};
    IMAGE_FILE_HEADER header{};
    if (!SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) ||
        !read(file, signature) || signature != IMAGE_NT_SIGNATURE || !read(file, header) ||
        header.TimeDateStamp != stamp) return false;
    if (header.Machine == IMAGE_FILE_MACHINE_AMD64 && header.SizeOfOptionalHeader >= sizeof(IMAGE_OPTIONAL_HEADER64)) {
        IMAGE_OPTIONAL_HEADER64 optional{};
        return read(file, optional) && optional.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
            optional.SizeOfImage == size;
    }
    if (header.Machine == IMAGE_FILE_MACHINE_I386 && header.SizeOfOptionalHeader >= sizeof(IMAGE_OPTIONAL_HEADER32)) {
        IMAGE_OPTIONAL_HEADER32 optional{};
        return read(file, optional) && optional.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
            optional.SizeOfImage == size;
    }
    return false;
}
}

class Symbols::Impl {
public:
    explicit Impl(const std::wstring& directory) : root(std::filesystem::absolute(directory)), handle(this) {
        const auto folder = root.wstring();
        if (!std::filesystem::is_directory(root) || folder.find_first_of(L";*") != std::wstring::npos ||
            folder.starts_with(L"\\\\"))
            throw std::invalid_argument("Provide one local directory for matching binaries and PDBs");
        const std::lock_guard lock(dbghelp_mutex);
        options = SymGetOptions();
        SymSetOptions(SYMOPT_NO_PROMPTS | SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS
                      | SYMOPT_IGNORE_NT_SYMPATH | SYMOPT_NO_IMAGE_SEARCH | SYMOPT_DISABLE_SYMSRV_AUTODETECT);
        if (!SymInitializeW(handle, folder.c_str(), FALSE)) {
            SymSetOptions(options);
            throw std::runtime_error("DbgHelp initialization failed");
        }
    }

    ~Impl() {
        const std::lock_guard lock(dbghelp_mutex);
        SymCleanup(handle);
        SymSetOptions(options);
    }

    std::optional<Symbol> resolve(std::string_view path, std::uint32_t stamp, std::uint64_t size, std::uint64_t rva) {
        if (!stamp || rva >= size || size > UINT32_MAX) return {};
        const auto offset = path.find_last_of("/\\");
        const auto basename = path.substr(offset == std::string_view::npos ? 0 : offset + 1);
        if (basename.empty() || basename.size() > 255 || basename == "." || basename == ".." ||
            basename.back() == '.' || basename.back() == ' ' || basename.find(':') != std::string_view::npos ||
            basename.find('\0') != std::string_view::npos) return {};

        const std::lock_guard lock(dbghelp_mutex);
        Key key{std::string(basename), stamp, size};
        auto module = modules.find(key);
        if (module == modules.end()) {
            if (modules.size() >= 2048) return {};
            module = modules.try_emplace(std::move(key), load(basename, stamp, size)).first;
        }
        const auto& index = module->second;
        const auto next = std::ranges::upper_bound(index.entries, rva, {}, &Entry::rva);
        if (next == index.entries.begin()) return {};
        const auto& entry = *std::prev(next);
        const auto displacement = rva - entry.rva;
        if (displacement && (index.export_only || displacement >= entry.size)) return {};
        return Symbol{entry.name, displacement, index.export_only};
    }

private:
    SymbolIndex load(std::string_view basename, std::uint32_t stamp, std::uint64_t size) {
        const auto length = static_cast<int>(basename.size());
        wchar_t name[256]{};
        const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, basename.data(), length,
                                                name, static_cast<int>(std::size(name) - 1));
        if (!count) return {};
        const auto file_path = root / name;
        const auto attrs = GetFileAttributesW(file_path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
            return {};
        File file{CreateFileW(file_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        if (file.value == INVALID_HANDLE_VALUE || !matches_image(file.value, stamp, size)) return {};
        if (!SetFilePointerEx(file.value, LARGE_INTEGER{}, nullptr, FILE_BEGIN)) return {};
        const auto base = SymLoadModuleExW(handle, file.value, file_path.c_str(), nullptr, next_base,
                                           static_cast<DWORD>(size), nullptr, 0);
        next_base += ((size + 65535) & ~std::uint64_t{65535}) + 65536;
        if (!base) return {};
        IMAGEHLP_MODULEW64 type{};
        type.SizeOfStruct = sizeof(type);
        SymbolIndex index{base, size, count_budget, name_budget};
        if (SymGetModuleInfoW64(handle, base, &type) &&
            (type.SymType == SymExport || (type.SymType == SymPdb && !type.PdbUnmatched))) {
            index.export_only = type.SymType == SymExport;
            if (!SymEnumSymbolsW(handle, base, L"*", index_symbol, &index)) index.incomplete = true;
        }
        SymUnloadModule64(handle, base);
        if (index.incomplete) return {};
        std::ranges::sort(index.entries, [](const Entry& a, const Entry& b) {
            if (a.rva != b.rva) return a.rva < b.rva;
            if (a.size != b.size) return a.size < b.size;
            return a.name < b.name;
        });
        count_budget -= index.entries.size();
        name_budget -= index.name_bytes;
        return index;
    }

    using Key = std::tuple<std::string, std::uint32_t, std::uint64_t>;
    std::filesystem::path root;
    HANDLE handle;
    DWORD options{};
    std::map<Key, SymbolIndex> modules;
    std::size_t count_budget{100'000}, name_budget{16u * 1024u * 1024u};
    DWORD64 next_base{0x0000000100000000};
};

Symbols::Symbols(const std::wstring& directory) : impl_(std::make_unique<Impl>(directory)) {}
Symbols::~Symbols() = default;
std::optional<Symbol> Symbols::resolve(std::string_view trace_path, std::uint32_t stamp,
                                       std::uint64_t size, std::uint64_t rva) {
    return impl_->resolve(trace_path, stamp, size, rva);
}
}

