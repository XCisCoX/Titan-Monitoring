#include "Monitor.hpp"
#include "Procfs.hpp"
#include "StorageEngine/Archive.hpp"
#include "Shared/Utf.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cmath>
#include <limits>
#include <sys/socket.h>
#include <unistd.h>

namespace titan::linux_monitor {
namespace {
class Builder {
public:
    explicit Builder(bool offline = false, std::uint64_t offset = 0) : offset_(offset) { view.offline = offline; view.row_offset = offset; }
    void consume(const Event& event) {
        if (!view.total) view.first = event.seconds;
        ++view.total; view.last = std::max(view.last, event.seconds); view.first = std::min(view.first, event.seconds);
        report.consume(event);
        if (event.id == 0x7f01) { view.endpoints.clear(); view.modules.clear(); view.trace.logical_processors = static_cast<unsigned>(event.value); }
        if (event.kind == Kind::driver && event.id == module_id) view.modules[event.name] = event;
        if (event.kind == Kind::network && event.id == endpoint_id) view.endpoints[event.source_sequence] = event;
        if (event.kind == Kind::network && event.id == packet_id) ++view.packets;
        const auto cost = event.name.size() + event.frames.size() * sizeof(std::uint64_t);
        if (view.offline && !view.rows.empty() && bytes_ + cost > 16 * 1024 * 1024) page_full_ = true;
        if (!view.offline || (!page_full_ && view.total > offset_ && view.total - offset_ <= 16384)) {
            view.rows.push_back(event); bytes_ += event.name.size() + event.frames.size() * sizeof(std::uint64_t);
            while (view.rows.size() > 16384 || (!view.offline && bytes_ > 16 * 1024 * 1024)) {
                bytes_ -= view.rows.front().name.size() + view.rows.front().frames.size() * sizeof(std::uint64_t); view.rows.pop_front();
            }
        }
        view.evicted = view.total - view.rows.size();
    }
    std::shared_ptr<const ViewSnapshot> snapshot() {
        auto result = std::make_shared<ViewSnapshot>(view);
        result->report = report.snapshot(view.trace.logical_processors);
        return result;
    }
    ViewSnapshot view;
private:
    dashboard::ReportBuilder report;
    std::uint64_t offset_{};
    std::size_t bytes_{};
    bool page_full_{};
};
}
Monitor::Monitor(std::string socket, unsigned categories, std::filesystem::path recording)
    : snapshot_(std::make_shared<ViewSnapshot>()), worker_([this, socket = std::move(socket), categories, recording = std::move(recording)](std::stop_token stop) {
        live(socket, categories, recording, stop);
    }) {}
Monitor::Monitor(std::filesystem::path report, double through, std::uint64_t offset)
    : snapshot_(std::make_shared<ViewSnapshot>()), worker_([this, report = std::move(report), through, offset](std::stop_token stop) {
        replay(report, through, offset, stop);
    }) {}
Monitor::~Monitor() { stop(); }
void Monitor::stop() {
    worker_.request_stop();
    const auto fd = socket_.load(); if (fd >= 0) shutdown(fd, SHUT_RDWR);
}
void Monitor::live(const std::string& socket_path, unsigned categories, const std::filesystem::path& recording, std::stop_token stop) {
    Builder builder;
    std::unique_ptr<ArchiveWriter> writer;
    std::filesystem::path pending;
    int connection = -1;
    try {
        if (!recording.empty()) {
            if (std::filesystem::exists(recording)) throw std::runtime_error("The recording already exists");
            std::filesystem::create_directories(recording.parent_path());
            pending = recording.string() + ".partial";
            writer = std::make_unique<ArchiveWriter>(widen_utf8(pending.string()), std::numeric_limits<std::int64_t>::max(), false);
            builder.view.recording = recording;
        }
        connection = connect_service(socket_path);
        socket_.store(connection);
        builder.view.service = connection >= 0;
        builder.view.source = connection >= 0 ? "TitanService / Linux procfs" : "Local procfs (collector service unavailable)";
        if (connection < 0 && (categories & 2048)) throw std::runtime_error("Packet recording needs TitanService and membership in the titan-monitor group");
        const auto append = [&](const Event& event) { if (writer) writer->append(event); builder.consume(event); };
        if (connection >= 0) {
            Request request; request.categories = categories;
            if (!write_all(connection, {reinterpret_cast<const unsigned char*>(&request), sizeof(request)}))
                throw std::runtime_error("Cannot subscribe to the Linux collector");
            std::vector<unsigned char> data;
            auto next_publish = std::chrono::steady_clock::now();
            std::uint64_t last_dropped{};
            while (!stop.stop_requested()) {
                Header header;
                if (!read_all(connection, {reinterpret_cast<unsigned char*>(&header), sizeof(header)})) {
                    if (stop.stop_requested()) break;
                    throw std::runtime_error("The Linux collector disconnected or stopped responding");
                }
                if (header.magic != protocol_magic || header.version != protocol_version || header.reserved || header.bytes > maximum_frame ||
                    header.count > 16384 || header.frequency != 1'000'000'000 || header.origin <= 0)
                    throw std::runtime_error("Invalid collector protocol frame");
                if (header.error) throw std::runtime_error(header.error == EACCES ?
                    "Packet access denied. An administrator can run: sudo adduser <your-user> titan-monitor" :
                    std::string("Linux collector: ") + std::strerror(header.error));
                builder.view.trace.origin = header.origin; builder.view.trace.clock_frequency = header.frequency;
                builder.view.trace.clock_type = 1; builder.view.trace.live_delivery_lost = header.dropped;
                builder.view.trace.events_lost = header.dropped; builder.view.trace.loss_known = true;
                if (header.dropped > last_dropped) {
                    Event loss; loss.kind = Kind::loss; loss.raw = monotonic_ns(); loss.seconds = (loss.raw - header.origin) / 1e9;
                    loss.name = "Linux packet / delivery drops"; loss.value = header.dropped - last_dropped; loss.has_value = true;
                    append(loss); last_dropped = header.dropped;
                }
                data.resize(header.bytes);
                if (!read_all(connection, data)) { if (stop.stop_requested()) break; throw std::runtime_error("Incomplete collector payload"); }
                std::span<const unsigned char> input(data);
                bool complete_sample{};
                for (unsigned i = 0; i < header.count; ++i) {
                    Event event;
                    if (!decode_event(input, event)) throw std::runtime_error("Invalid collector event");
                    if (event.id == 0x6fff) complete_sample = true;
                    append(event);
                }
                if (!input.empty()) throw std::runtime_error("Unexpected collector data");
                if (complete_sample || std::chrono::steady_clock::now() >= next_publish) {
                    snapshot_.store(builder.snapshot()); next_publish = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
                }
            }
        } else {
            ProcfsSampler sampler;
            builder.view.trace.origin = sampler.origin(); builder.view.trace.clock_frequency = 1'000'000'000; builder.view.trace.clock_type = 1;
            std::mutex wait_mutex; std::condition_variable_any wake; std::unique_lock lock(wait_mutex);
            while (!stop.stop_requested()) {
                const auto sample = sampler.sample(categories & 2, categories & 16);
                for (const auto& event : sample.events) if (category_selected(event, categories)) append(select_categories(event, categories));
                snapshot_.store(builder.snapshot());
                wake.wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
            }
        }
        builder.view.trace.events = builder.view.total;
        if (writer) {
            writer->finish(builder.view.trace); writer.reset();
            if (::link(pending.c_str(), recording.c_str())) throw std::runtime_error(std::string("Cannot finalize recording: ") + std::strerror(errno));
            if (::unlink(pending.c_str())) throw std::runtime_error("Recording saved, but the incomplete-file link could not be removed");
            builder.view.saved = true;
        }
    } catch (const std::exception& error) {
        builder.view.error = error.what();
        try { if (writer) writer->finish(builder.view.trace, false); } catch (...) {}
        writer.reset();
        if (!pending.empty() && std::filesystem::exists(pending)) builder.view.recording = pending;
    }
    socket_.store(-1);
    if (connection >= 0) close(connection);
    builder.view.finished = true;
    snapshot_.store(builder.snapshot());
}
void Monitor::replay(const std::filesystem::path& file, double through, std::uint64_t offset, std::stop_token stop) {
    Builder builder(true, offset);
    builder.view.recording = file; builder.view.source = "Recorded file / view only";
    try {
        auto next_publish = std::chrono::steady_clock::now();
        builder.view.trace = replay_archive(widen_utf8(file.string()), [&](const Event& event) {
            builder.consume(event);
            if (std::chrono::steady_clock::now() >= next_publish) {
                snapshot_.store(builder.snapshot()); next_publish = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            }
        }, stop, -INFINITY, through, &builder.view.trace);
    } catch (const std::exception& error) { builder.view.error = error.what(); }
    builder.view.finished = true;
    snapshot_.store(builder.snapshot());
}
}
