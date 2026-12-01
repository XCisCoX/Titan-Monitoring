#include "Collector/SymbolEngine/Symbols.hpp"
#include <windows.h>
#include <filesystem>
#include <iostream>

int main() {
    // Resolve a known exported address from this machine's matching local image.
    const auto module = GetModuleHandleW(L"ntdll.dll");
    const auto function = GetProcAddress(module, "RtlGetVersion");
    if (!module || !function) return 1;
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const auto offset = reinterpret_cast<std::uintptr_t>(function) - base;
    wchar_t path[MAX_PATH]{};
    const auto length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return 1;
    titan::Symbols symbols(std::filesystem::path(path).parent_path().wstring());
    const auto result = symbols.resolve("\\Device\\foreign\\ntdll.dll", nt->FileHeader.TimeDateStamp,
                                        nt->OptionalHeader.SizeOfImage, offset);
    if (!result || result->name.empty() || result->displacement != 0) {
        std::cerr << "DbgHelp did not resolve a known matching export\n";
        return 1;
    }
    if (symbols.resolve("ntdll.dll", nt->FileHeader.TimeDateStamp ^ 1, nt->OptionalHeader.SizeOfImage, offset) ||
        symbols.resolve("ntdll.dll", nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage,
                        nt->OptionalHeader.SizeOfImage)) return 1;
    std::cout << result->name << (result->export_only ? " (matched PE export)" : " (PDB)") << '\n';
}

