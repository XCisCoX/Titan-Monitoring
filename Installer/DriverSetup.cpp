#include <windows.h>
#include <setupapi.h>
#include <wincrypt.h>

#include <array>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
constexpr wchar_t driver_name[] = L"TitanMonitor";
constexpr wchar_t collector_name[] = L"TitanService";

struct Service {
    SC_HANDLE handle{};
    ~Service() { if (handle) CloseServiceHandle(handle); }
};

DWORD report(const char* operation, DWORD error) {
    std::cerr << operation << " failed (0x" << std::hex << error << ")\n";
    // Keep installer control codes separate from Win32/SetupAPI failures.
    return ERROR_INSTALL_FAILURE;
}

DWORD check_test_policy() {
    // SystemCodeIntegrityInformation and its TESTSIGN bit are documented for this query.
    constexpr ULONG code_integrity_class = 103;
    constexpr ULONG test_signing_allowed = 0x02;
    struct Integrity { ULONG length; ULONG options; } info{sizeof(Integrity), 0};
    using Query = LONG (WINAPI*)(ULONG, void*, ULONG, ULONG*);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = ntdll ? reinterpret_cast<Query>(GetProcAddress(ntdll, "NtQuerySystemInformation")) : nullptr;
    if (!query || query(code_integrity_class, &info, sizeof(info), nullptr) < 0 ||
        !(info.options & test_signing_allowed))
        return report("Windows test-signing mode is required; prepare and restart the isolated test VM",
                      ERROR_DRIVER_BLOCKED);
    return ERROR_SUCCESS;
}

bool regular_file(const std::filesystem::path& path) {
    const auto attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

DWORD check_driver_files(const std::filesystem::path& dir) {
    if (!regular_file(dir / L"TitanMonitor.inf") || !regular_file(dir / L"TitanMonitor.sys") ||
        !regular_file(dir / L"TitanMonitor.cat")) return ERROR_FILE_NOT_FOUND;

    const auto inf_path = dir / L"TitanMonitor.inf";
    HINF inf = SetupOpenInfFileW(inf_path.c_str(), nullptr, INF_STYLE_WIN4, nullptr);
    if (inf == INVALID_HANDLE_VALUE) return GetLastError();
    const auto matches = [&](const wchar_t* section, const wchar_t* key, DWORD field, const wchar_t* expected) {
        INFCONTEXT context{};
        wchar_t value[MAX_PATH]{};
        return SetupFindFirstLineW(inf, section, key, &context) &&
               SetupGetStringFieldW(&context, field, value, MAX_PATH, nullptr) &&
               CompareStringOrdinal(value, -1, expected, -1, TRUE) == CSTR_EQUAL;
    };
    const bool titan_package =
        matches(L"Version", L"CatalogFile", 1, L"TitanMonitor.cat") &&
        matches(L"DefaultInstall.NTamd64.Services", L"AddService", 1, driver_name) &&
        SetupGetLineCountW(inf, L"DefaultInstall.NTamd64.Services") == 1 &&
        (matches(L"TitanService", L"ServiceBinary", 1, L".\\TitanMonitor.sys") ||
         matches(L"TitanService", L"ServiceBinary", 1, L"%13%\\TitanMonitor.sys") ||
         matches(L"TitanService", L"ServiceBinary", 1, (dir / L"TitanMonitor.sys").c_str())) &&
        matches(L"TitanService", L"ServiceType", 1, L"1") &&
        matches(L"TitanService", L"StartType", 1, L"3");
    SetupCloseInfFile(inf);
    return titan_package ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

DWORD verify(const std::filesystem::path& dir, bool allow_test_root = false) {
    if (const auto error = check_driver_files(dir); error)
        return report("Check the TITAN primitive driver package files", error);

    const auto inf_path = dir / L"TitanMonitor.inf";
    SP_INF_SIGNER_INFO_W signer{};
    signer.cbSize = sizeof(signer);
    if (!SetupVerifyInfFileW(inf_path.c_str(), nullptr, &signer)) {
        const auto error = GetLastError();
        // SetupAPI returns FALSE for Authenticode-only catalogs, including trusted publishers.
        if (error == ERROR_AUTHENTICODE_TRUSTED_PUBLISHER) return ERROR_SUCCESS;
        if (allow_test_root && error == static_cast<DWORD>(CERT_E_UNTRUSTEDROOT)) return ERROR_SUCCESS;
        return report("Verify the driver INF signature and catalog; a trusted signed TITAN package is required",
                      error);
    }
    return ERROR_SUCCESS;
}

struct Certificate {
    PCCERT_CONTEXT value{};
    ~Certificate() { if (value) CertFreeCertificateContext(value); }
};

struct CertStore {
    HCERTSTORE value{};
    ~CertStore() { if (value) CertCloseStore(value, 0); }
};

DWORD test_trust(const std::filesystem::path& root, std::wstring_view pin, bool enroll) {
    constexpr DWORD trust_required = 5101;
    if (const auto error = check_test_policy(); error) return error;
    const auto driver = root / L"Driver";
    if (const auto error = verify(driver, true); error) return error;
    const auto path = driver / L"TitanDriverTest.cer";
    if (!regular_file(path)) return report("Locate the bundled test certificate", ERROR_FILE_NOT_FOUND);
    const auto size = std::filesystem::file_size(path);
    if (!size || size > 16 * 1024) return report("Check test certificate size", ERROR_INVALID_DATA);
    std::array<BYTE, 16 * 1024> der{};
    std::ifstream input(path, std::ios::binary);
    if (!input.read(reinterpret_cast<char*>(der.data()), static_cast<std::streamsize>(size)) ||
        input.peek() != std::char_traits<char>::eof()) return report("Read test certificate", ERROR_INVALID_DATA);
    std::array<BYTE, 32> sha256{};
    DWORD length = sizeof(sha256);
    if (!CryptHashCertificate2(L"SHA256", 0, nullptr, der.data(), static_cast<DWORD>(size), sha256.data(), &length)
        || length != sha256.size()) return report("Hash test certificate", GetLastError());
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::array<wchar_t, 64> fingerprint{};
    for (std::size_t i = 0; i < sha256.size(); ++i) {
        fingerprint[2 * i] = hex[sha256[i] >> 4];
        fingerprint[2 * i + 1] = hex[sha256[i] & 15];
    }
    if (pin.size() != fingerprint.size() ||
        CompareStringOrdinal(pin.data(), static_cast<int>(pin.size()), fingerprint.data(),
                             static_cast<int>(fingerprint.size()), TRUE) != CSTR_EQUAL)
        return report("Match certificate against the installer fingerprint", ERROR_INVALID_DATA);

    Certificate cert{CertCreateCertificateContext(X509_ASN_ENCODING, der.data(), static_cast<DWORD>(size))};
    if (!cert.value) return report("Decode test certificate", GetLastError());
    if (CertVerifyTimeValidity(nullptr, cert.value->pCertInfo) != 0)
        return report("Check test certificate validity period", static_cast<DWORD>(CERT_E_EXPIRED));
    std::array<BYTE, 20> sha1{};
    length = sizeof(sha1);
    if (!CertGetCertificateContextProperty(cert.value, CERT_SHA1_HASH_PROP_ID, sha1.data(), &length)
        || length != sha1.size()) return report("Identify test certificate in Windows stores", GetLastError());
    CRYPT_HASH_BLOB hash{length, sha1.data()};
    const DWORD flags = CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_OPEN_EXISTING_FLAG |
                        (enroll ? 0 : CERT_STORE_READONLY_FLAG);
    CertStore root_store{CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, flags, L"ROOT")};
    if (!root_store.value) return report("Open Local Machine Trusted Root store", GetLastError());
    CertStore publisher{CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, flags, L"TrustedPublisher")};
    if (!publisher.value) return report("Open Local Machine Trusted Publishers store", GetLastError());
    Certificate known_root{CertFindCertificateInStore(root_store.value, X509_ASN_ENCODING, 0,
                                                     CERT_FIND_SHA1_HASH, &hash, nullptr)};
    Certificate known_publisher{CertFindCertificateInStore(publisher.value, X509_ASN_ENCODING, 0,
                                                          CERT_FIND_SHA1_HASH, &hash, nullptr)};
    if (!enroll) return known_root.value && known_publisher.value ? ERROR_SUCCESS : trust_required;

    Certificate added_root;
    if (!known_root.value && !CertAddCertificateContextToStore(root_store.value, cert.value, CERT_STORE_ADD_NEW,
                                                               &added_root.value))
        return report("Trust TITAN test certificate on this machine", GetLastError());
    if (!known_publisher.value &&
        !CertAddCertificateContextToStore(publisher.value, cert.value, CERT_STORE_ADD_NEW, nullptr)) {
        const auto error = GetLastError();
        if (added_root.value) {
            if (!CertDeleteCertificateFromStore(added_root.value)) report("Rollback test root trust", GetLastError());
            added_root.value = nullptr;
        }
        return report("Trust TITAN test publisher on this machine", error);
    }
    return ERROR_SUCCESS;
}

using DriverOperation = BOOL (WINAPI*)(HWND, LPCWSTR, DWORD, PBOOL);

DWORD driver_package(const char* operation, PCWSTR inf, bool& reboot) {
    const HMODULE library = LoadLibraryExW(L"newdev.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) return GetLastError();
    const auto apply = reinterpret_cast<DriverOperation>(GetProcAddress(library, operation));
    BOOL restart{};
    const auto status = !apply ? ERROR_PROC_NOT_FOUND :
        apply(nullptr, inf, 0, &restart) ? ERROR_SUCCESS : GetLastError();
    FreeLibrary(library);
    reboot = reboot || restart != FALSE;
    return status;
}

DWORD absent(SC_HANDLE manager, const wchar_t* name) {
    Service service{OpenServiceW(manager, name, SERVICE_QUERY_STATUS)};
    if (service.handle) return ERROR_SERVICE_EXISTS;
    const auto error = GetLastError();
    return error == ERROR_SERVICE_DOES_NOT_EXIST ? ERROR_SUCCESS : error;
}

DWORD read_service_config(SC_HANDLE service, std::vector<BYTE>& config) {
    DWORD needed{};
    if (QueryServiceConfigW(service, nullptr, 0, &needed) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed < sizeof(QUERY_SERVICE_CONFIGW) || needed > 65536)
        return ERROR_INVALID_DATA;
    config.resize(needed);
    if (!QueryServiceConfigW(service, reinterpret_cast<QUERY_SERVICE_CONFIGW*>(config.data()), needed, &needed))
        return GetLastError();
    return ERROR_SUCCESS;
}

DWORD wait_state(SC_HANDLE service, DWORD wanted) {
    const auto deadline = GetTickCount64() + 30'000;
    while (GetTickCount64() < deadline) {
        SERVICE_STATUS_PROCESS status{};
        DWORD bytes{};
        if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status),
                                  sizeof(status), &bytes)) return GetLastError();
        if (status.dwCurrentState == wanted) return ERROR_SUCCESS;
        if (wanted == SERVICE_RUNNING && status.dwCurrentState == SERVICE_STOPPED)
            return status.dwWin32ExitCode ? status.dwWin32ExitCode : ERROR_SERVICE_NOT_ACTIVE;
        Sleep(100);
    }
    return ERROR_TIMEOUT;
}

DWORD start_service(SC_HANDLE manager, const wchar_t* name) {
    Service service{OpenServiceW(manager, name, SERVICE_START | SERVICE_QUERY_STATUS)};
    if (!service.handle) return GetLastError();
    if (!StartServiceW(service.handle, 0, nullptr)) {
        const auto error = GetLastError();
        if (error != ERROR_SERVICE_ALREADY_RUNNING) return error;
    }
    return wait_state(service.handle, SERVICE_RUNNING);
}

DWORD stop_service(SC_HANDLE manager, const wchar_t* name, bool remove) {
    Service service{OpenServiceW(manager, name, SERVICE_STOP | SERVICE_QUERY_STATUS | (remove ? DELETE : 0))};
    if (!service.handle) {
        const auto error = GetLastError();
        return error == ERROR_SERVICE_DOES_NOT_EXIST ? ERROR_SUCCESS : error;
    }
    SERVICE_STATUS status{};
    if (!ControlService(service.handle, SERVICE_CONTROL_STOP, &status)) {
        const auto error = GetLastError();
        if (error != ERROR_SERVICE_NOT_ACTIVE) {
            if (!QueryServiceStatus(service.handle, &status) || status.dwCurrentState != SERVICE_STOP_PENDING)
                return error;
        }
    }
    if (const auto error = wait_state(service.handle, SERVICE_STOPPED); error) return error;
    if (remove && !DeleteService(service.handle)) {
        const auto error = GetLastError();
        if (error != ERROR_SERVICE_MARKED_FOR_DELETE) return error;
    }
    return ERROR_SUCCESS;
}

bool equal_path(std::wstring_view first, std::wstring_view second) {
    return first.size() == second.size() && !first.empty() &&
        CompareStringOrdinal(first.data(), static_cast<int>(first.size()), second.data(),
                             static_cast<int>(second.size()), TRUE) == CSTR_EQUAL;
}

constexpr std::wstring_view repository_prefix = L"titanmonitor.inf_amd64_";

bool titan_repository_name(std::wstring_view folder) {
    return folder.size() > repository_prefix.size() &&
        equal_path(folder.substr(0, repository_prefix.size()), repository_prefix) &&
        std::ranges::all_of(folder.substr(repository_prefix.size()), [](wchar_t ch) {
            return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f') || (ch >= L'A' && ch <= L'F');
        });
}

bool same_file(const std::filesystem::path& first, const std::filesystem::path& second) {
    if (!regular_file(first) || !regular_file(second)) return false;
    std::error_code error;
    const auto first_size = std::filesystem::file_size(first, error);
    if (error || first_size > 32ull * 1024 * 1024 || std::filesystem::file_size(second, error) != first_size ||
        error) return false;
    std::ifstream left(first, std::ios::binary), right(second, std::ios::binary);
    if (!left || !right) return false;
    std::array<char, 8192> a{}, b{};
    auto remaining = first_size;
    while (remaining) {
        const auto bytes = static_cast<std::streamsize>((std::min)(remaining, std::uintmax_t{a.size()}));
        if (!left.read(a.data(), bytes) || !right.read(b.data(), bytes) ||
            !std::equal(a.begin(), a.begin() + bytes, b.begin())) return false;
        remaining -= bytes;
    }
    return left.peek() == std::char_traits<char>::eof() && right.peek() == std::char_traits<char>::eof();
}

DWORD check_store_package(const std::filesystem::path& folder) {
    const auto attributes = GetFileAttributesW(folder.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError();
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return ERROR_INVALID_DATA;
    if (const auto error = check_driver_files(folder); error) return error;
    wchar_t published[MAX_PATH]{};
    using PublishedName = BOOL (WINAPI*)(PCWSTR, PWSTR, DWORD, PDWORD);
    const auto setup = GetModuleHandleW(L"setupapi.dll");
    const auto publish = setup ? reinterpret_cast<PublishedName>(GetProcAddress(setup, "SetupGetInfPublishedNameW")) : nullptr;
    if (!publish) return ERROR_PROC_NOT_FOUND;
    const auto inf = folder / L"TitanMonitor.inf";
    if (!publish(inf.c_str(), published, static_cast<DWORD>(std::size(published)), nullptr)) return GetLastError();
    const auto filename = std::filesystem::path(published).filename().native();
    const std::wstring_view name(filename);
    if (name.size() <= 7 || !equal_path(name.substr(0, 3), L"oem") || !equal_path(name.substr(name.size() - 4), L".inf") ||
        !std::ranges::all_of(name.substr(3, name.size() - 7), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))
        return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}

DWORD find_driver_package(SC_HANDLE manager, const std::filesystem::path& source,
                          std::filesystem::path& stored_inf) {
    wchar_t system[MAX_PATH]{}, windows[MAX_PATH]{};
    const auto sys_chars = GetSystemDirectoryW(system, MAX_PATH);
    const auto win_chars = GetSystemWindowsDirectoryW(windows, MAX_PATH);
    if (!sys_chars || !win_chars || sys_chars >= MAX_PATH || win_chars >= MAX_PATH) return ERROR_PATH_NOT_FOUND;
    const auto repository = std::filesystem::path(system) / L"DriverStore" / L"FileRepository";
    Service driver{OpenServiceW(manager, driver_name, SERVICE_QUERY_CONFIG)};
    if (driver.handle) {
        std::vector<BYTE> bytes;
        if (const auto error = read_service_config(driver.handle, bytes); error) return error;
        const auto* config = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(bytes.data());
        if (config->dwServiceType != SERVICE_KERNEL_DRIVER || !config->lpBinaryPathName) return ERROR_INVALID_DATA;
        std::wstring path(config->lpBinaryPathName);
        constexpr std::wstring_view system_root = LR"(\SystemRoot\)";
        constexpr std::wstring_view native_prefix = LR"(\??\)";
        if (equal_path(std::wstring_view(path).substr(0, system_root.size()), system_root))
            path.replace(0, system_root.size() - 1, windows);
        else if (equal_path(std::wstring_view(path).substr(0, native_prefix.size()), native_prefix))
            path.erase(0, native_prefix.size());
        const std::filesystem::path binary(path);
        const auto folder = binary.parent_path();
        if (!equal_path(folder.parent_path().native(), repository.native()) ||
            !titan_repository_name(folder.filename().native()) ||
            !equal_path(binary.filename().native(), L"TitanMonitor.sys"))
            return ERROR_INVALID_DATA;
        if (const auto error = check_store_package(folder); error) return error;
        stored_inf = folder / L"TitanMonitor.inf";
        return ERROR_SUCCESS;
    }
    const auto open_error = GetLastError();
    if (open_error != ERROR_SERVICE_DOES_NOT_EXIST) return open_error;

    // A previous attempt can leave a staged package after the service is gone.
    // In that case require a unique byte-for-byte match to the bundled package.
    std::error_code scan_error;
    std::filesystem::directory_iterator entry(repository, scan_error), end;
    for (; !scan_error && entry != end; entry.increment(scan_error)) {
        const auto folder = entry->path();
        if (!titan_repository_name(folder.filename().native()) ||
            !same_file(source / L"TitanMonitor.inf", folder / L"TitanMonitor.inf") ||
            !same_file(source / L"TitanMonitor.cat", folder / L"TitanMonitor.cat") ||
            !same_file(source / L"TitanMonitor.sys", folder / L"TitanMonitor.sys")) continue;
        if (!stored_inf.empty()) return ERROR_DUP_NAME;
        if (const auto error = check_store_package(folder); error) return error;
        stored_inf = folder / L"TitanMonitor.inf";
    }
    return scan_error ? static_cast<DWORD>(scan_error.value()) : ERROR_SUCCESS;
}

DWORD remove_driver_package(SC_HANDLE manager, const std::filesystem::path& stored_inf, bool& reboot) {
    if (stored_inf.empty()) return ERROR_SUCCESS;
    if (const auto error = stop_service(manager, driver_name, false); error) return error;
    if (const auto error = driver_package("DiUninstallDriverW", stored_inf.c_str(), reboot); error) return error;
    return reboot ? ERROR_SUCCESS : stop_service(manager, driver_name, true);
}

DWORD remove_driver(SC_HANDLE manager, const std::filesystem::path& source, bool& reboot) {
    std::filesystem::path stored_inf;
    if (const auto error = find_driver_package(manager, source, stored_inf); error) return error;
    return remove_driver_package(manager, stored_inf, reboot);
}

DWORD install(const std::filesystem::path& root) {
    const auto driver = root / L"Driver";
    if (const auto error = verify(driver); error) return error;
    const auto executable = root / L"bin" / L"TitanService.exe";
    if (!regular_file(executable)) return report("Locate TitanService.exe", ERROR_FILE_NOT_FOUND);
    Service manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE)};
    if (!manager.handle) return report("Open Service Control Manager", GetLastError());
    for (const auto name : {driver_name, collector_name}) {
        if (const auto error = absent(manager.handle, name); error)
            return report("Check for a previous TITAN driver or service; uninstall it first", error);
    }

    bool reboot{};
    const auto inf = driver / L"TitanMonitor.inf";
    const auto command = L"\"" + executable.wstring() + L"\"";
    constexpr wchar_t dependencies[] = L"TitanMonitor\0";
    if (const auto error = driver_package("DiInstallDriverW", inf.c_str(), reboot); error)
        return report("Install the driver through Windows driver-package policy", error);
    bool collector_created{};
    const auto rollback = [&] {
        if (collector_created) {
            if (const auto error = stop_service(manager.handle, collector_name, true); error) {
                report("Rollback collector", error);
                return ERROR_INSTALL_SUSPEND;
            }
        }
        if (const auto error = remove_driver(manager.handle, driver, reboot); error) {
            report("Rollback driver package", error);
            return ERROR_INSTALL_SUSPEND;
        }
        return reboot ? ERROR_INSTALL_SUSPEND : ERROR_INSTALL_FAILURE;
    };

    {
        Service collector{CreateServiceW(manager.handle, collector_name, L"TITAN Kernel Observatory Collector",
            SERVICE_QUERY_STATUS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
            command.c_str(), nullptr, nullptr, dependencies, nullptr, nullptr)};
        if (!collector.handle) {
            report("Register TitanService", GetLastError());
            return rollback();
        }
        collector_created = true;
    }
    if (reboot) return ERROR_SUCCESS_REBOOT_REQUIRED;
    if (const auto error = start_service(manager.handle, driver_name); error) {
        report("Start TitanMonitor; check Windows Code Integrity policy and package signature", error);
        return rollback();
    }
    if (const auto error = start_service(manager.handle, collector_name); error) {
        report("Start TitanService", error);
        return rollback();
    }
    return ERROR_SUCCESS;
}

DWORD uninstall(const std::filesystem::path& root) {
    Service manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.handle) return report("Open Service Control Manager", GetLastError());
    if (const auto error = stop_service(manager.handle, collector_name, false); error)
        return report("Stop TitanService", error);
    bool reboot{};
    if (const auto error = remove_driver(manager.handle, root / L"Driver", reboot); error)
        return report("Remove the TITAN driver package", error);
    if (const auto error = stop_service(manager.handle, collector_name, true); error)
        return report("Remove TitanService registration", error);
    return reboot ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS;
}

DWORD prepare_upgrade(const std::filesystem::path& root, const std::filesystem::path& incoming) {
    if (const auto error = verify(incoming); error) return error;
    Service manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.handle) return report("Open Service Control Manager", GetLastError());

    std::filesystem::path stored_inf;
    if (const auto error = find_driver_package(manager.handle, root / L"Driver", stored_inf); error) {
        if (error == ERROR_SERVICE_MARKED_FOR_DELETE) return ERROR_FAIL_REBOOT_REQUIRED;
        return report("Locate the existing TITAN driver package", error);
    }
    bool collector_running{};
    {
        Service collector{OpenServiceW(manager.handle, collector_name, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG)};
        if (collector.handle) {
            std::vector<BYTE> bytes;
            if (const auto error = read_service_config(collector.handle, bytes); error)
                return report("Verify the existing TitanService registration", error);
            const auto* config = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(bytes.data());
            const auto executable = L"\"" + (root / L"bin" / L"TitanService.exe").wstring() + L"\"";
            if (config->dwServiceType != SERVICE_WIN32_OWN_PROCESS || !config->lpBinaryPathName ||
                !equal_path(config->lpBinaryPathName, executable))
                return report("Verify the existing TitanService executable path", ERROR_INVALID_DATA);
            SERVICE_STATUS status{};
            if (!QueryServiceStatus(collector.handle, &status)) return report("Query TitanService", GetLastError());
            collector_running = status.dwCurrentState == SERVICE_RUNNING;
        } else {
            const auto error = GetLastError();
            if (error == ERROR_SERVICE_MARKED_FOR_DELETE) return ERROR_FAIL_REBOOT_REQUIRED;
            if (error != ERROR_SERVICE_DOES_NOT_EXIST) return report("Open TitanService", error);
        }
    }

    if (const auto error = stop_service(manager.handle, collector_name, false); error)
        return report("Stop TitanService before replacing the driver", error);
    bool reboot{};
    if (const auto error = remove_driver_package(manager.handle, stored_inf, reboot); error) {
        if (error == ERROR_SERVICE_MARKED_FOR_DELETE) return ERROR_FAIL_REBOOT_REQUIRED;
        if (collector_running) {
            if (const auto restart = start_service(manager.handle, collector_name); restart)
                report("Restart the existing TitanService", restart);
        }
        return report("Remove the existing TITAN driver package before installing the replacement", error);
    }
    if (reboot) return ERROR_FAIL_REBOOT_REQUIRED;
    if (const auto error = stop_service(manager.handle, collector_name, true); error) {
        if (error == ERROR_SERVICE_MARKED_FOR_DELETE) return ERROR_FAIL_REBOOT_REQUIRED;
        return report("Remove the existing TitanService registration", error);
    }
    // A caller can still hold an SCM handle even after DeleteService succeeds.
    for (const auto name : {driver_name, collector_name}) {
        if (const auto error = absent(manager.handle, name); error) {
            if (error == ERROR_SERVICE_MARKED_FOR_DELETE || error == ERROR_SERVICE_EXISTS)
                return ERROR_FAIL_REBOOT_REQUIRED;
            return report("Confirm old TITAN service registrations were removed", error);
        }
    }
    return ERROR_SUCCESS;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3 && argc != 4) {
        std::cerr << "Usage: TitanDriverSetup verify <driver-folder> | install <app-folder> | uninstall <app-folder>\n";
        return ERROR_INVALID_PARAMETER;
    }
    try {
        const auto path = std::filesystem::absolute(argv[2]);
        const std::wstring_view command(argv[1]);
        if (argc == 4) {
            if (command == L"test-trust-status" || command == L"trust-test")
                return test_trust(path, argv[3], command == L"trust-test");
            if (command == L"prepare-upgrade")
                return prepare_upgrade(path, std::filesystem::absolute(argv[3]));
            return ERROR_INVALID_PARAMETER;
        }
        if (command == L"verify") return verify(path);
        // Packaging can inspect an untrusted test signature. Installation always uses normal trust policy.
        if (command == L"verify-test") return verify(path, true);
        if (command == L"test-policy") return check_test_policy();
        if (command == L"install-test") {
            if (const auto error = check_test_policy(); error) return error;
            return install(path);
        }
        if (command == L"install") return install(path);
        if (command == L"check-uninstall") {
            Service manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
            if (!manager.handle) return report("Open Service Control Manager", GetLastError());
            std::filesystem::path stored_inf;
            if (const auto error = find_driver_package(manager.handle, path / L"Driver", stored_inf); error)
                return report("Locate the installed TITAN driver package", error);
            if (!stored_inf.empty()) std::wcout << stored_inf.native() << L'\n';
            return ERROR_SUCCESS;
        }
        if (command == L"uninstall") return uninstall(path);
        return ERROR_INVALID_PARAMETER;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return ERROR_INSTALL_FAILURE;
    }
}

