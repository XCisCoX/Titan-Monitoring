#pragma once
#include "Collector/Trace.hpp"
#include <limits>
#include <memory>

namespace titan {
class ArchiveWriter {
public:
    ArchiveWriter(const std::wstring& new_file, std::uint64_t compressed_budget, bool circular);
    ~ArchiveWriter();
    ArchiveWriter(const ArchiveWriter&) = delete;
    ArchiveWriter& operator=(const ArchiveWriter&) = delete;

    void append(const Event&);
    // Seal metadata and commit the final batch. If collection fails, omit finish().
    void finish(const TraceStats&);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

TraceStats replay_archive(const std::wstring&, const std::function<void(const Event&)>&,
                         std::stop_token, double from = -std::numeric_limits<double>::infinity(),
                         double to = std::numeric_limits<double>::infinity(), TraceStats* progress = nullptr);
}

