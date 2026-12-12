#pragma once

#include "CorrelationEngine/DriverProfiler.hpp"

namespace titan::dashboard {

struct DriverIdentity {
    std::string file, description, company, version, architecture, sha256, signature, subject, issuer, pdb, minifilter_altitude;
    std::vector<std::string> imports, exports;
    std::optional<std::uint32_t> entry_rva;
    bool matching_image{}, limited{};
};

DriverIdentity inspect_driver_image(const std::wstring& local_path, const std::optional<KernelImage>& trace_image,
                                    const std::string& matched_service);

}
