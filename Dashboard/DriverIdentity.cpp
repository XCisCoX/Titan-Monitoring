#include "Dashboard/DriverIdentity.hpp"
#include "Shared/Utf.hpp"
#include <bcrypt.h>
#include <wincrypt.h>
#include <mscat.h>
#include <softpub.h>
#include <wintrust.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <span>

namespace titan::dashboard {
namespace {
struct Handle {
    HANDLE value{};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

struct View {
    const unsigned char* bytes{};
    ~View() { if (bytes) UnmapViewOfFile(bytes); }
};

std::string hash_text(std::span<const unsigned char> bytes, bool uppercase = false) {
    const char* digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (auto byte : bytes) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}

std::string sha256(std::span<const unsigned char> bytes) {
    std::array<unsigned char, 32> digest{};
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    const auto status = BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(bytes.data()),
        static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return status < 0 ? std::string{} : hash_text(digest);
}

std::string filter_altitude(const std::string& service) {
    if (service.empty() || service.size() > 1024 || service.find(',') != std::string::npos) return {};
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, service.data(),
        static_cast<int>(service.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring service_name(length, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, service.data(), static_cast<int>(service.size()),
                        service_name.data(), length);
    struct Library {
        HMODULE module = LoadLibraryExW(L"fltlib.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        ~Library() { if (module) FreeLibrary(module); }
    } library;
    if (!library.module) return {};
    // fltUserStructures.h defines this ABI. Use dynamic binding on toolchains without FltLib.
    enum class FilterClass : int { aggregate_basic = 1 };
    using First = HRESULT (WINAPI*)(FilterClass, LPVOID, DWORD, LPDWORD, LPHANDLE);
    using Next = HRESULT (WINAPI*)(HANDLE, FilterClass, LPVOID, DWORD, LPDWORD);
    using Close = HRESULT (WINAPI*)(HANDLE);
    const auto first = reinterpret_cast<First>(GetProcAddress(library.module, "FilterFindFirst"));
    const auto next = reinterpret_cast<Next>(GetProcAddress(library.module, "FilterFindNext"));
    const auto close = reinterpret_cast<Close>(GetProcAddress(library.module, "FilterFindClose"));
    if (!first || !next || !close) return {};
    struct Enumeration {
        Close close;
        HANDLE value{INVALID_HANDLE_VALUE};
        ~Enumeration() { if (value != INVALID_HANDLE_VALUE) close(value); }
    } cursor{close};
    struct MiniFilter {
        DWORD entry_offset, flags, frame_id, instances;
        USHORT name_length, name_offset, altitude_length, altitude_offset;
    };
    static_assert(sizeof(MiniFilter) == 24);
    std::vector<unsigned char> data(64 * 1024);
    const auto bytes = static_cast<DWORD>(data.size());
    DWORD available{};
    auto status = first(FilterClass::aggregate_basic, data.data(), bytes, &available, &cursor.value);
    std::string result;
    for (unsigned index = 0; index < 2048 && SUCCEEDED(status); ++index) {
        if (available < 8 || available > data.size()) return {};
        MiniFilter item{};
        std::memcpy(&item, data.data(), (std::min)(sizeof(item), static_cast<std::size_t>(available)));
        const auto text_at = [&](USHORT offset, USHORT size) {
            std::wstring text;
            if (size % sizeof(wchar_t) || offset < sizeof(item) || offset > available || size > available - offset)
                return text;
            text.resize(size / sizeof(wchar_t));
            std::memcpy(text.data(), data.data() + offset, size);
            return text;
        };
        if (available >= sizeof(item) && (item.flags & 1u)) {
            const auto name = text_at(item.name_offset, item.name_length);
            if (!name.empty() && CompareStringOrdinal(name.data(), static_cast<int>(name.size()),
                    service_name.data(), length, TRUE) == CSTR_EQUAL) {
                const auto altitude = utf8(text_at(item.altitude_offset, item.altitude_length));
                if (!result.empty() && altitude != result) return {};
                result = altitude;
            }
        }
        status = next(cursor.value, FilterClass::aggregate_basic, data.data(), bytes, &available);
    }
    return status == HRESULT_FROM_WIN32(ERROR_NO_MORE_ITEMS) ? result : std::string{};
}

std::string cert_name(PCCERT_CONTEXT certificate, DWORD flags) {
    if (!certificate) return {};
    const auto count = CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, flags, nullptr, nullptr, 0);
    if (count < 2 || count > 32768) return {};
    std::wstring result(count, L'\0');
    if (CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, flags, nullptr, result.data(), count) != count)
        return {};
    result.pop_back();
    return utf8(result);
}

LONG verify(DWORD choice, void* entry, DriverIdentity& result) {
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = choice;
    if (choice == WTD_CHOICE_FILE) data.pFile = static_cast<WINTRUST_FILE_INFO*>(entry);
    else data.pCatalog = static_cast<WINTRUST_CATALOG_INFO*>(entry);
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    const auto status = WinVerifyTrust(nullptr, &action, &data);
    if (status == ERROR_SUCCESS) {
        const auto provider = WTHelperProvDataFromStateData(data.hWVTStateData);
        const auto signer = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
        if (signer && signer->csCertChain && signer->pasCertChain) {
            result.subject = cert_name(signer->pasCertChain[0].pCert, 0);
            result.issuer = cert_name(signer->pasCertChain[0].pCert, CERT_NAME_ISSUER_FLAG);
        }
    }
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &data);
    return status;
}

bool catalog_signature(HANDLE file, const std::wstring& path, const wchar_t* algorithm, DriverIdentity& result) {
    struct Context {
        HCATADMIN value{};
        ~Context() { if (value) CryptCATAdminReleaseContext(value, 0); }
    } admin;
    if (!CryptCATAdminAcquireContext2(&admin.value, nullptr, algorithm, nullptr, 0)) return false;
    std::array<unsigned char, 64> digest{};
    DWORD size = static_cast<DWORD>(digest.size());
    if (!CryptCATAdminCalcHashFromFileHandle2(admin.value, file, &size, digest.data(), 0) ||
        !size || size > digest.size()) return false;
    const auto hex = hash_text(std::span(digest).first(size), true);
    const std::wstring tag(hex.begin(), hex.end());
    auto catalog = CryptCATAdminEnumCatalogFromHash(admin.value, digest.data(), size, 0, nullptr);
    unsigned attempts{};
    while (catalog) {
        CATALOG_INFO info{};
        info.cbStruct = sizeof(info);
        if (CryptCATCatalogInfoFromContext(catalog, &info, 0)) {
            WINTRUST_CATALOG_INFO member{};
            member.cbStruct = sizeof(member);
            member.pcwszCatalogFilePath = info.wszCatalogFile;
            member.pcwszMemberTag = tag.c_str();
            member.pcwszMemberFilePath = path.c_str();
            member.hMemberFile = file;
            member.pbCalculatedFileHash = digest.data();
            member.cbCalculatedFileHash = size;
            member.hCatAdmin = admin.value;
            if (verify(WTD_CHOICE_CATALOG, &member, result) == ERROR_SUCCESS) {
                CryptCATAdminReleaseCatalogContext(admin.value, catalog, 0);
                return true;
            }
        }
        if (++attempts == 8) {
            CryptCATAdminReleaseCatalogContext(admin.value, catalog, 0);
            break;
        }
        catalog = CryptCATAdminEnumCatalogFromHash(admin.value, digest.data(), size, 0, &catalog);
    }
    return false;
}

void identity_version(const std::wstring& path, DriverIdentity& output) {
    DWORD unused{};
    const auto size = GetFileVersionInfoSizeW(path.c_str(), &unused);
    if (!size || size > 1024 * 1024) return;
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return;
    LPVOID value{};
    UINT count{};
    if (VerQueryValueW(data.data(), L"\\", &value, &count) && count >= sizeof(VS_FIXEDFILEINFO)) {
        const auto& version = *static_cast<const VS_FIXEDFILEINFO*>(value);
        if (version.dwSignature == VS_FFI_SIGNATURE)
            output.version = std::to_string(HIWORD(version.dwFileVersionMS)) + "." +
                std::to_string(LOWORD(version.dwFileVersionMS)) + "." +
                std::to_string(HIWORD(version.dwFileVersionLS)) + "." + std::to_string(LOWORD(version.dwFileVersionLS));
    }
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", &value, &count) || count < 4) return;
    WORD translation[2]{};
    std::memcpy(translation, value, sizeof(translation));
    const auto field = [&](const wchar_t* name) {
        wchar_t query[80]{};
        std::swprintf(query, std::size(query), L"\\StringFileInfo\\%04x%04x\\%ls",
                      unsigned(translation[0]), unsigned(translation[1]), name);
        LPVOID text{};
        UINT size{};
        if (!VerQueryValueW(data.data(), query, &text, &size) || !size) return std::string{};
        auto source = std::wstring_view(static_cast<const wchar_t*>(text), size);
        return utf8(source.substr(0, source.find(L'\0')));
    };
    output.description = field(L"FileDescription");
    output.company = field(L"CompanyName");
}

class Pe {
public:
    explicit Pe(std::span<const unsigned char> bytes) : bytes_(bytes) {}
    bool inspect(const std::optional<KernelImage>& trace, DriverIdentity& output) {
        IMAGE_DOS_HEADER dos{};
        DWORD signature{};
        IMAGE_FILE_HEADER file{};
        if (!read(0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < sizeof(dos) ||
            !read(dos.e_lfanew, signature) || signature != IMAGE_NT_SIGNATURE ||
            !read(std::uint64_t{static_cast<DWORD>(dos.e_lfanew)} + 4, file) ||
            !file.NumberOfSections || file.NumberOfSections > 96) return false;
        const auto optional = static_cast<std::uint64_t>(dos.e_lfanew) + 4 + sizeof(file);
        WORD magic{};
        if (!read(optional, magic)) return false;
        bool valid{};
        if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) valid = read_optional<IMAGE_OPTIONAL_HEADER64>(optional, file);
        if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) valid = read_optional<IMAGE_OPTIONAL_HEADER32>(optional, file);
        if (!valid) return false;
        output.matching_image = trace && trace->stamp && trace->stamp == file.TimeDateStamp && trace->size == image_size_;
        if (trace && !output.matching_image) return false;
        switch (file.Machine) {
        case IMAGE_FILE_MACHINE_AMD64: output.architecture = "x64"; break;
        case IMAGE_FILE_MACHINE_ARM64: output.architecture = "ARM64"; break;
        case IMAGE_FILE_MACHINE_I386: output.architecture = "x86"; break;
        default: break;
        }
        if (entry_ && entry_ < image_size_) output.entry_rva = entry_;
        read_imports(output);
        read_exports(output);
        read_pdb(output);
        return true;
    }

private:
    template<class T> bool read(std::uint64_t offset, T& data) const {
        if (offset > bytes_.size() || sizeof(T) > bytes_.size() - offset) return false;
        std::memcpy(&data, bytes_.data() + offset, sizeof(T));
        return true;
    }
    template<class T> bool read_optional(std::uint64_t offset, const IMAGE_FILE_HEADER& file) {
        T optional{};
        if (file.SizeOfOptionalHeader < sizeof(T) || !read(offset, optional)) return false;
        headers_ = optional.SizeOfHeaders;
        image_size_ = optional.SizeOfImage;
        entry_ = optional.AddressOfEntryPoint;
        wide_ = sizeof(T) == sizeof(IMAGE_OPTIONAL_HEADER64);
        for (std::size_t i = 0; i < (std::min)(std::size(directories_),
                static_cast<std::size_t>(optional.NumberOfRvaAndSizes)); ++i)
            directories_[i] = optional.DataDirectory[i];
        for (unsigned i = 0; i < file.NumberOfSections; ++i) {
            IMAGE_SECTION_HEADER section{};
            if (!read(offset + file.SizeOfOptionalHeader + i * sizeof(section), section)) return false;
            sections_.push_back(section);
        }
        return true;
    }
    std::span<const unsigned char> raw(std::uint64_t offset, std::uint64_t size) const {
        if (offset > bytes_.size() || size > bytes_.size() - offset) return {};
        return bytes_.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(size));
    }
    std::span<const unsigned char> region(std::uint64_t rva) const {
        if (rva >= image_size_) return {};
        if (rva < headers_) return raw(rva, headers_ - rva);
        for (const auto& section : sections_) {
            if (rva < section.VirtualAddress) continue;
            const auto displacement = rva - section.VirtualAddress;
            if (displacement < section.SizeOfRawData)
                return raw(std::uint64_t{section.PointerToRawData} + displacement, section.SizeOfRawData - displacement);
        }
        return {};
    }
    template<class T> bool read_rva(std::uint64_t rva, T& value) const {
        const auto available = region(rva);
        if (available.size() < sizeof(value)) return false;
        std::memcpy(&value, available.data(), sizeof(value));
        return true;
    }
    static std::string terminated(std::span<const unsigned char> bytes) {
        bytes = bytes.first((std::min)(bytes.size(), std::size_t{1024}));
        const auto end = std::ranges::find(bytes, 0);
        if (end == bytes.end() || end == bytes.begin()) return {};
        return ansi_utf8({reinterpret_cast<const char*>(bytes.data()), static_cast<std::size_t>(end - bytes.begin())});
    }
    void read_imports(DriverIdentity& output) const {
        const auto& directory = directories_[IMAGE_DIRECTORY_ENTRY_IMPORT];
        const auto count = directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
        for (std::size_t i = 0; i < count && i < 256; ++i) {
            IMAGE_IMPORT_DESCRIPTOR item{};
            if (!read_rva(std::uint64_t{directory.VirtualAddress} + i * sizeof(item), item) || !item.Name) break;
            const auto library = terminated(region(item.Name));
            if (library.empty()) continue;
            const auto thunk = item.OriginalFirstThunk ? item.OriginalFirstThunk : item.FirstThunk;
            output.imports.push_back(library);
            for (std::size_t index = 0; thunk && output.imports.size() < 2048; ++index) {
                std::uint64_t entry{};
                if (wide_) {
                    if (!read_rva(thunk + index * 8, entry)) break;
                } else {
                    std::uint32_t small{};
                    if (!read_rva(thunk + index * 4, small)) break;
                    entry = small;
                }
                if (!entry) break;
                const auto ordinal_flag = wide_ ? IMAGE_ORDINAL_FLAG64 : std::uint64_t{IMAGE_ORDINAL_FLAG32};
                auto name = entry & ordinal_flag ? "#" + std::to_string(entry & 0xFFFF)
                    : terminated(region(entry + sizeof(WORD)));
                if (name.empty()) break;
                output.imports.push_back(library + "!" + name);
            }
            if (output.imports.size() >= 2048) { output.limited = true; break; }
        }
        if (count > 256) output.limited = true;
    }
    void read_exports(DriverIdentity& output) const {
        const auto& directory = directories_[IMAGE_DIRECTORY_ENTRY_EXPORT];
        IMAGE_EXPORT_DIRECTORY table{};
        if (!directory.VirtualAddress || directory.Size < sizeof(table) || !read_rva(directory.VirtualAddress, table)) return;
        if (table.NumberOfFunctions > 2048 || table.NumberOfNames > 2048) output.limited = true;
        std::vector<bool> named((std::min)(DWORD{2048}, table.NumberOfFunctions));
        for (unsigned i = 0; i < table.NumberOfNames && i < 2048; ++i) {
            DWORD rva{};
            WORD ordinal{};
            if (!read_rva(std::uint64_t{table.AddressOfNames} + i * sizeof(rva), rva) ||
                !read_rva(std::uint64_t{table.AddressOfNameOrdinals} + i * sizeof(ordinal), ordinal) ||
                ordinal >= table.NumberOfFunctions) break;
            auto name = terminated(region(rva));
            if (!name.empty()) output.exports.push_back(std::move(name));
            if (ordinal < named.size()) named[ordinal] = true;
        }
        for (std::size_t i = 0; i < named.size() && output.exports.size() < 2048; ++i) if (!named[i]) {
            DWORD routine{};
            if (!read_rva(std::uint64_t{table.AddressOfFunctions} + i * sizeof(routine), routine)) break;
            if (routine) output.exports.push_back("#" + std::to_string(std::uint64_t{table.Base} + i));
        }
    }
    void read_pdb(DriverIdentity& output) const {
        const auto& directory = directories_[IMAGE_DIRECTORY_ENTRY_DEBUG];
        for (std::size_t i = 0; i < directory.Size / sizeof(IMAGE_DEBUG_DIRECTORY) && i < 32; ++i) {
            IMAGE_DEBUG_DIRECTORY item{};
            if (!read_rva(std::uint64_t{directory.VirtualAddress} + i * sizeof(item), item)) return;
            if (item.Type != IMAGE_DEBUG_TYPE_CODEVIEW || item.SizeOfData <= 24) continue;
            const auto data = raw(item.PointerToRawData, item.SizeOfData);
            if (data.size() < 25 || std::memcmp(data.data(), "RSDS", 4) != 0) continue;
            const auto path = terminated(data.subspan(24));
            if (!path.empty()) output.pdb = path.substr(path.find_last_of("/\\") + 1);
            break;
        }
    }
    std::span<const unsigned char> bytes_;
    std::vector<IMAGE_SECTION_HEADER> sections_;
    std::uint32_t headers_{}, image_size_{}, entry_{};
    IMAGE_DATA_DIRECTORY directories_[IMAGE_NUMBEROF_DIRECTORY_ENTRIES]{};
    bool wide_{};
};
}

DriverIdentity inspect_driver_image(const std::wstring& path, const std::optional<KernelImage>& trace,
                                    const std::string& matched_service) {
    DriverIdentity result;
    result.minifilter_altitude = filter_altitude(matched_service);
    Handle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) return result;
    BY_HANDLE_FILE_INFORMATION attributes{};
    LARGE_INTEGER size{};
    if (!GetFileInformationByHandle(file.value, &attributes) ||
        attributes.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT) ||
        !GetFileSizeEx(file.value, &size) || size.QuadPart <= 0 || size.QuadPart > 256 * 1024 * 1024) return result;
    Handle mapping{CreateFileMappingW(file.value, nullptr, PAGE_READONLY, 0, 0, nullptr)};
    if (!mapping.value) return result;
    View view{static_cast<const unsigned char*>(MapViewOfFile(mapping.value, FILE_MAP_READ, 0, 0, 0))};
    if (!view.bytes) return result;
    const std::span bytes(view.bytes, static_cast<std::size_t>(size.QuadPart));
    if (!Pe(bytes).inspect(trace, result)) return result;
    result.file = utf8(path);
    result.sha256 = sha256(bytes);
    identity_version(path, result);
    WINTRUST_FILE_INFO item{};
    item.cbStruct = sizeof(item);
    item.pcwszFilePath = path.c_str();
    item.hFile = file.value;
    if (verify(WTD_CHOICE_FILE, &item, result) == ERROR_SUCCESS) result.signature = "Embedded signature verified locally";
    else if (catalog_signature(file.value, path, BCRYPT_SHA256_ALGORITHM, result) ||
             catalog_signature(file.value, path, BCRYPT_SHA1_ALGORITHM, result))
        result.signature = "Installed catalog signature verified locally";
    else result.signature = "Trust could not be verified locally";
    return result;
}

}
