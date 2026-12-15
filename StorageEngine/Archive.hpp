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
    void finish(const TraceStats&, bool complete = true);
    // Optional attachments are chunked and compressed; existing event readers remain compatible.
    void attach_file(const std::string& name, const std::wstring& path);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

TraceStats replay_archive(const std::wstring&, const std::function<void(const Event&)>&,
                         std::stop_token, double from = -std::numeric_limits<double>::infinity(),
                         double to = std::numeric_limits<double>::infinity(), TraceStats* progress = nullptr);
std::vector<std::string> archive_attachments(const std::wstring& path);
void extract_archive_attachment(const std::wstring& archive, const std::string& name,
                                const std::wstring& new_file);
}

