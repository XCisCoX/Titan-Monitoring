#include "Dashboard/DriverProfileView.hpp"
#include "Dashboard/DriverIdentity.hpp"
#include "Collector/SymbolEngine/Symbols.hpp"
#include "Collector/ETW/HardwareSources.hpp"

#include <imgui.h>
#include <implot.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <future>
#include <limits>
#include <set>
#include <tuple>

namespace titan::dashboard {
namespace {
constexpr auto table_style = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;

unsigned long long number(std::uint64_t value) { return static_cast<unsigned long long>(value); }

void field(const char* label, const std::string& value) {
    if (value.empty()) ImGui::TextDisabled("%s  Unavailable", label);
    else ImGui::TextWrapped("%s  %s", label, value.c_str());
}

void percentiles(const Distribution& values, double scale, const char* unit) {
    ImGui::Text("P50 %.3f  P90 %.3f  P95 %.3f  P99 %.3f  P99.9 %.3f %s", values.p50 * scale,
        values.p90 * scale, values.p95 * scale, values.p99 * scale, values.p999 * scale, unit);
}

void latency(const char* label, const DriverLatency& value) {
    ImGui::PushID(label);
    ImGui::SeparatorText(label);
    if (!value.count) ImGui::TextDisabled("Unavailable. No attributed records.");
    else ImGui::Text("%llu observed · %llu timed", number(value.count), number(value.timed));
    if (value.timed) ImGui::Text("Total %.3f ms · mean %.3f us · maximum %.3f us",
        value.total * 1000., value.total * 1e6 / value.timed, value.maximum * 1e6);
    if (value.recent) {
        ImGui::TextDisabled("%llu most recent timed records", number(value.recent_count));
        percentiles(*value.recent, 1e6, "us");
    }
    ImGui::PopID();
}

void history(const DriverUsage& driver, bool interrupts) {
    if (driver.history.empty() ||
        (!interrupts && !std::ranges::any_of(driver.history, [](const auto& bin) { return bin.delivered != 0; })) ||
        (interrupts && !driver.dpc.timed && !driver.isr.timed)) return;
    std::array<double, 120> time{}, a{}, b{};
    const auto count = (std::min)(driver.history.size(), time.size());
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    for (std::size_t i = 0; i < count; ++i) {
        const auto& point = driver.history[i];
        time[i] = point.second + .5;
        if (interrupts) {
            a[i] = point.dpc_seconds ? point.dpc_seconds * 1000. : nan;
            b[i] = point.isr_seconds ? point.isr_seconds * 1000. : nan;
        } else {
            a[i] = point.capacity_percent.value_or(nan);
            b[i] = point.delivered && point.samples ? 100. * point.samples / point.delivered : nan;
        }
    }
    if (ImPlot::BeginPlot(interrupts ? "##interrupts" : "##cpu", ImVec2(-1, 200))) {
        ImPlot::SetupAxes("Trace time (s)", interrupts ? "Observed time (ms)" : "%");
        ImPlot::PlotLine(interrupts ? "DPC" : "System capacity estimate", time.data(), a.data(), static_cast<int>(count));
        ImPlot::PlotLine(interrupts ? "ISR" : "Delivered sample share", time.data(), b.data(), static_cast<int>(count));
        ImPlot::EndPlot();
    }
}

void cpu(const DriverUsage& driver, const DriverReport& report) {
    if (driver.current_capacity)
        ImGui::Text("Current system capacity estimate  %.3f%%", *driver.current_capacity);
    else ImGui::TextDisabled("System capacity estimate unavailable for the current window");
    if (report.delivered_samples && (driver.samples || driver.active)) ImGui::Text(
        "Delivered sample share  %.3f%% · %llu / %llu records in %.0f s",
        100. * driver.samples / report.delivered_samples, number(driver.samples),
        number(report.delivered_samples), report.window_seconds);
    if (driver.session_samples) ImGui::Text("Exclusive coverage  %llu samples", number(driver.session_samples));
    if (driver.estimated_cpu_seconds) ImGui::Text("Estimated exclusive CPU time  %.5f CPU s", *driver.estimated_cpu_seconds);
    if (driver.inclusive_samples) ImGui::Text("Inclusive stack coverage  %llu samples · %llu matched driver leaf stacks",
        number(driver.inclusive_samples), number(driver.stack_samples));
    else ImGui::TextDisabled("Inclusive CPU coverage unavailable. Matching stacks are required.");
    if (driver.cpu_windows) {
        ImGui::Text("Retained one-second capacity estimates · mean %.3f%% · peak %.3f%%",
            driver.cpu_windows->mean, driver.cpu_windows->maximum);
        percentiles(*driver.cpu_windows, 1., "%");
    }
    ImGui::TextDisabled("ETW sampled estimate. Capacity uses recorded sample intervals and logical processor count.");
    history(driver, false);
    if (!driver.processors.empty() && ImGui::BeginTable("cpu-cores", 2, table_style)) {
        ImGui::TableSetupColumn("ETW processor index");
        ImGui::TableSetupColumn("Exclusive samples");
        ImGui::TableHeadersRow();
        const auto maximum = std::ranges::max_element(driver.processors, {}, &std::pair<std::uint32_t, std::uint64_t>::second);
        for (const auto& [processor, count] : driver.processors) {
            ImGui::TableNextColumn(); ImGui::Text("%u", processor);
            ImGui::TableNextColumn();
            ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, ImGui::ColorConvertFloat4ToU32(
                {.37f, .50f, .80f, static_cast<float>(.45 * count / maximum->second)}));
            ImGui::Text("%llu", number(count));
        }
        ImGui::EndTable();
    }
}

void memory(const DriverUsage& driver, const DriverReport& report) {
    if (driver.image) ImGui::Text("Mapped image  %llu bytes", number(driver.image->size));
    ImGui::TextDisabled("Resident image bytes and locked memory unavailable");
    const auto& pool = driver.pool;
    if (!pool.allocations) {
        ImGui::TextDisabled("%s", report.pool_records ? "No attributable allocations in delivered pool records"
                                                       : "Pool telemetry unavailable. Capture with pool stacks.");
        return;
    }
    ImGui::Text("Observed outstanding  %llu bytes · %llu allocations", number(pool.paged + pool.nonpaged + pool.other),
        number(pool.outstanding_count));
    ImGui::Text("Paged  %llu B · nonpaged  %llu B · other pool type  %llu B",
        number(pool.paged), number(pool.nonpaged), number(pool.other));
    ImGui::Text("Observed peak  %llu B · largest allocation  %llu B", number(pool.peak), number(pool.largest));
    ImGui::Text("Allocated  %llu B / %llu · matched frees  %llu B / %llu",
        number(pool.bytes_allocated), number(pool.allocations), number(pool.bytes_freed), number(pool.frees));
    if (pool.oldest_seconds) ImGui::Text("Oldest outstanding  %.3f s", *pool.oldest_seconds);
    if (pool.observed_outstanding_at_unload)
        ImGui::Text("Last observed unload  %llu B outstanding", number(*pool.observed_outstanding_at_unload));
    if (pool.sizes) percentiles(*pool.sizes, 1., "B");
    if (pool.lifetimes) percentiles(*pool.lifetimes, 1., "s lifetime");
    ImGui::TextDisabled("Stack-inferred owner. Outstanding bytes cover allocations observed during capture.");
    ImGui::TextDisabled("Session pool diagnostics  %llu unattributed allocations · %llu unmatched frees",
        number(report.pool_unknown), number(report.unmatched_frees));
    if (ImGui::BeginTable("pool-tags", 4, table_style)) {
        ImGui::TableSetupColumn("Pool tag");
        ImGui::TableSetupColumn("Allocations");
        ImGui::TableSetupColumn("Allocated bytes");
        ImGui::TableSetupColumn("Outstanding bytes");
        ImGui::TableHeadersRow();
        for (const auto& tag : pool.tags) {
            char text[5]{};
            for (unsigned i = 0; i < 4; ++i) {
                const auto ch = (tag.tag >> (8 * i)) & 255;
                text[i] = ch >= 32 && ch < 127 ? static_cast<char>(ch) : '.';
            }
            ImGui::TableNextColumn(); ImGui::Text("%s [%08X]", text, tag.tag);
            ImGui::TableNextColumn(); ImGui::Text("%llu", number(tag.allocations));
            ImGui::TableNextColumn(); ImGui::Text("%llu", number(tag.allocated));
            ImGui::TableNextColumn(); ImGui::Text("%llu", number(tag.outstanding));
        }
        ImGui::EndTable();
    }
}

const char* major_name(std::uint16_t major) {
    switch (major) {
    case 0x00: return "CREATE";
    case 0x02: return "CLOSE";
    case 0x03: return "READ";
    case 0x04: return "WRITE";
    case 0x05: return "QUERY_INFORMATION";
    case 0x06: return "SET_INFORMATION";
    case 0x09: return "FLUSH_BUFFERS";
    case 0x0d: return "FILE_SYSTEM_CONTROL";
    case 0x0e: return "DEVICE_CONTROL";
    case 0x0f: return "INTERNAL_DEVICE_CONTROL";
    case 0x12: return "CLEANUP";
    case 0x16: return "POWER";
    case 0x17: return "SYSTEM_CONTROL";
    case 0x1b: return "PNP";
    default: return "Other major function";
    }
}

void io(const DriverUsage& driver, const DriverReport& report) {
    latency("IRP dispatch call to return", driver.irp);
    ImGui::TextDisabled("ETW dispatch routine ownership and matched call/return wall time.");
    ImGui::TextDisabled("Request completion, status, IOCTL code and per-driver throughput unavailable.");
    if (!report.irp_records) ImGui::TextDisabled("Capture must include ETW driver dispatch events.");
    if (!driver.irp_major.empty() && ImGui::BeginTable("irp-major", 2, table_style)) {
        ImGui::TableSetupColumn("Major function");
        ImGui::TableSetupColumn("Dispatch calls");
        ImGui::TableHeadersRow();
        for (const auto& [major, count] : driver.irp_major) {
            ImGui::TableNextColumn(); ImGui::Text("0x%02X  %s", unsigned(major), major_name(major));
            ImGui::TableNextColumn(); ImGui::Text("%llu", number(count));
        }
        ImGui::EndTable();
    }
}

class Inspector {
public:
    void use(const DriverUsage& driver, const std::wstring& path, std::int64_t origin) {
        const auto stamp = driver.image ? driver.image->stamp : 0;
        if (path == path_ && stamp == stamp_ && driver.path == driver_ && origin == origin_) return;
        driver_ = driver.path;
        origin_ = origin;
        path_ = path;
        stamp_ = stamp;
        ++generation_;
        identity_ = {};
        symbols_.clear();
        identity_checked_ = false;
        paused_ = false;
        bookmarked_.clear();
    }

    void identity(const DriverUsage& driver) {
        if (image_task_.valid() && image_task_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto [generation, image] = image_task_.get();
                if (generation == generation_) { identity_ = std::move(image); identity_checked_ = true; }
            } catch (...) { identity_checked_ = true; }
        }
        if (!image_task_.valid() && !path_.empty() && !identity_checked_) {
            image_task_ = std::async(std::launch::async, [path = path_, trace = driver.image, generation = generation_] {
                return std::pair{generation, inspect_driver_image(path, trace)};
            });
        }
        field("Image path", driver.path);
        field("SCM service", driver.service_name);
        field("Service name in SCM", driver.service_display);
        if (driver.service_type) ImGui::Text("Service type  0x%X", unsigned(*driver.service_type));
        if (driver.start_type) {
            constexpr std::array names{"Boot", "System", "Automatic", "Demand", "Disabled"};
            const auto code = *driver.start_type;
            ImGui::Text("Startup type  %s", code < names.size() ? names[code] : "Unknown");
        }
        if (driver.image) {
            const auto& image = *driver.image;
            ImGui::Text("Image virtual size  %llu bytes · PE stamp %08X", number(image.size), image.stamp);
            if (image.opaque) ImGui::TextDisabled("Raw image base and range unavailable through the live feed");
            else ImGui::Text("Image range  0x%llX to 0x%llX", number(image.base), number(image.base + image.size - 1));
            if (image.rundown) ImGui::Text("Image present at first observation  %.6f s", image.first_seconds);
            else ImGui::Text("Image loaded  %.6f s", image.first_seconds);
            if (image.unload_seconds) ImGui::Text("Image unloaded  %.6f s", *image.unload_seconds);
        }
        if (image_task_.valid()) ImGui::TextDisabled("Reading local image metadata…");
        else if (identity_.file.empty()) ImGui::TextDisabled("A matching local PE image is unavailable.");
        else {
            field("Description", identity_.description);
            field("Manufacturer", identity_.company);
            field("File version", identity_.version);
            field("Architecture", identity_.architecture);
            field("SHA-256", identity_.sha256);
            field("Signature", identity_.signature);
            field("Signer", identity_.subject);
            field("Issuer", identity_.issuer);
            field("PDB reference", identity_.pdb);
            if (identity_.entry_rva) {
                ImGui::Text("Entry point RVA  0x%X", *identity_.entry_rva);
                if (driver.image && !driver.image->opaque)
                    ImGui::Text("Entry point  0x%llX", number(driver.image->base + *identity_.entry_rva));
            }
            if (identity_.limited) ImGui::TextDisabled("PE imports or exports reached the display limit.");
            image_names("Imports", identity_.imports);
            image_names("Exports", identity_.exports);
        }
    }

    void functions(const DriverUsage& driver) {
        if (symbol_task_.valid() && symbol_task_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto [generation, resolved] = symbol_task_.get();
                if (generation == generation_) symbols_ = std::move(resolved);
            } catch (...) { symbols_.clear(); }
        }
        if (driver.hotspots.empty()) { ImGui::TextDisabled("No sampled image offsets are available."); return; }
        search_.Draw("Search RVA or symbol");
        ImGui::SameLine();
        ImGui::BeginDisabled(path_.empty() || path_.starts_with(L"\\\\") || symbol_task_.valid());
        if (ImGui::Button("Resolve local symbols")) {
            symbol_task_ = std::async(std::launch::async, [generation = generation_, path = path_,
                    trace_path = driver.path, hotspots = driver.hotspots] {
                Symbols resolver(std::filesystem::path(path).parent_path().wstring());
                decltype(symbols_) resolved;
                for (const auto& hit : hotspots) if (auto name = resolver.resolve(trace_path, hit.stamp, hit.size, hit.rva))
                    resolved.emplace(std::tuple{hit.stamp, hit.size, hit.rva}, std::move(*name));
                return std::pair{generation, std::move(resolved)};
            });
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("ETW sampled instruction sites. Inclusive counts cover matched stack records.");
        if (driver.dropped_detail) ImGui::TextDisabled("%llu detail records exceeded a retention limit.",
            number(driver.dropped_detail));
        std::vector<const DriverHotspot*> order;
        for (const auto& point : driver.hotspots) order.push_back(&point);
        std::ranges::sort(order, [](const auto* a, const auto* b) {
            return std::tie(a->exclusive, a->inclusive, a->rva) > std::tie(b->exclusive, b->inclusive, b->rva);
        });
        if (ImGui::BeginTable("functions", 5, table_style | ImGuiTableFlags_ScrollY, ImVec2(-1, 330))) {
            ImGui::TableSetupColumn("RVA"); ImGui::TableSetupColumn("PE stamp");
            ImGui::TableSetupColumn("Exclusive"); ImGui::TableSetupColumn("Inclusive"); ImGui::TableSetupColumn("Symbol");
            ImGui::TableHeadersRow();
            for (const auto* point : order) {
                char offset[24]{};
                std::snprintf(offset, sizeof(offset), "0x%llX", number(point->rva));
                const auto symbol = symbols_.find({point->stamp, point->size, point->rva});
                const auto name = symbol == symbols_.end() ? "" : symbol->second.name.c_str();
                if (!search_.PassFilter(offset) && (!*name || !search_.PassFilter(name))) continue;
                ImGui::TableNextColumn(); ImGui::TextUnformatted(offset);
                ImGui::TableNextColumn(); ImGui::Text("%08X", point->stamp);
                ImGui::TableNextColumn(); ImGui::Text("%llu", number(point->exclusive));
                ImGui::TableNextColumn();
                if (driver.inclusive_samples) ImGui::Text("%llu", number(point->inclusive));
                else ImGui::TextDisabled("Unavailable");
                ImGui::TableNextColumn();
                if (*name) ImGui::Text("%s + 0x%llX%s", name, number(symbol->second.displacement),
                    symbol->second.export_only ? " (export)" : "");
                else ImGui::TextDisabled("Unresolved");
            }
            ImGui::EndTable();
        }
    }

    void timeline(const Snapshot& snapshot, const DriverUsage& driver) {
        if (ImGui::Button(paused_ ? "Resume" : "Pause")) {
            paused_ = !paused_;
            if (paused_) frozen_ = timeline_rows(snapshot, driver);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Bookmarks only", &only_marked_);
        ImGui::SameLine();
        timeline_filter_.Draw("Filter activity, PID, TID or CPU");
        const auto rows = paused_ ? frozen_ : timeline_rows(snapshot, driver);
        if (rows.empty()) { ImGui::TextDisabled("No attributable retained events."); return; }
        ImGui::TextDisabled("%zu retained matches · covering %.3f to %.3f s", rows.size(),
            rows.back().event.seconds, rows.front().event.seconds);
        if (!ImGui::BeginTable("driver-timeline", 6, table_style | ImGuiTableFlags_ScrollY, ImVec2(-1, 320))) return;
        ImGui::TableSetupColumn("Bookmark"); ImGui::TableSetupColumn("Time (s)");
        ImGui::TableSetupColumn("Event"); ImGui::TableSetupColumn("CPU");
        ImGui::TableSetupColumn("PID / TID"); ImGui::TableSetupColumn("Duration");
        ImGui::TableHeadersRow();
        for (const auto& row : rows) {
            const auto& event = row.event;
            bool bookmarked = bookmarked_.contains(row.id);
            if (only_marked_ && !bookmarked) continue;
            char label[144]{};
            std::snprintf(label, std::size(label), "%s CPU %u PID %u TID %u",
                kind_name(event.kind), event.cpu, event.pid, event.tid);
            if (!timeline_filter_.PassFilter(label)) continue;
            ImGui::PushID(static_cast<int>(row.id));
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##bookmark", &bookmarked)) {
                if (bookmarked && bookmarked_.size() < 512) bookmarked_.insert(row.id);
                if (!bookmarked) bookmarked_.erase(row.id);
            }
            ImGui::TableNextColumn(); ImGui::Text("%.6f", event.seconds);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(kind_name(event.kind));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", record_quality(event));
            ImGui::TableNextColumn();
            if (event.cpu != unknown_id) ImGui::Text("%u", event.cpu); else ImGui::TextDisabled("—");
            ImGui::TableNextColumn();
            const auto id = [](std::uint32_t value) { return value == unknown_id ? std::string("—") : std::to_string(value); };
            ImGui::Text("%s / %s", id(event.pid).c_str(), id(event.tid).c_str());
            ImGui::TableNextColumn();
            if (event.has_duration) ImGui::Text("%.2f us", event.duration_seconds * 1e6); else ImGui::TextDisabled("—");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

private:
    static void image_names(const char* title, const std::vector<std::string>& values) {
        if (values.empty() || !ImGui::TreeNode(title, "%s (%zu)", title, values.size())) return;
        if (ImGui::BeginChild(title, ImVec2(0, 170), ImGuiChildFlags_Borders)) {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(values.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                ImGui::TextUnformatted(values[i].c_str());
        }
        ImGui::EndChild();
        ImGui::TreePop();
    }

    struct TimelineRow { std::uint64_t id; Event event; };
    static std::vector<TimelineRow> timeline_rows(const Snapshot& snapshot, const DriverUsage& driver) {
        std::vector<TimelineRow> result;
        for (auto it = snapshot.rows.rbegin(); it != snapshot.rows.rend() && result.size() < 384; ++it) {
            const auto& event = it->event;
            if (it->observation.module == driver.path ||
                ((event.kind == Kind::image_load || event.kind == Kind::image_unload) &&
                 event.pid == 0 && event.name == driver.path)) {
                auto copy = event;
                copy.frames.clear();
                result.push_back({it->id, std::move(copy)});
            }
        }
        return result;
    }
    std::wstring path_;
    std::string driver_;
    std::int64_t origin_{};
    std::uint32_t stamp_{};
    std::uint64_t generation_{};
    DriverIdentity identity_;
    bool identity_checked_{}, paused_{}, only_marked_{};
    std::future<std::pair<std::uint64_t, DriverIdentity>> image_task_;
    std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint64_t>, Symbol> symbols_;
    std::future<std::pair<std::uint64_t, decltype(symbols_)>> symbol_task_;
    ImGuiTextFilter search_, timeline_filter_;
    std::set<std::uint64_t> bookmarked_;
    std::vector<TimelineRow> frozen_;
};

struct FlameNode {
    std::uint64_t count{};
    std::map<std::pair<std::uint32_t, std::uint64_t>, FlameNode> children;
};

void flame_level(const FlameNode& root, ImVec2 origin, float width, unsigned depth) {
    if (width < 2.f || !root.count || depth >= 16) return;
    auto* draw = ImGui::GetWindowDrawList();
    for (const auto& [location, frame] : root.children) {
        const float span = width * static_cast<float>(double(frame.count) / root.count);
        const ImVec2 end{origin.x + span, origin.y + 21};
        const auto hue = static_cast<float>((location.second >> 3) % 80) / 80.f;
        if (span >= 2.f) {
            draw->AddRectFilled(origin, ImVec2(end.x - 1, end.y - 1),
                ImGui::ColorConvertFloat4ToU32({.29f + hue * .32f, .24f + hue * .25f, .48f + hue * .27f, 1.f}));
            if (ImGui::IsMouseHoveringRect(origin, end)) ImGui::SetTooltip("RVA 0x%llX · stamp %08X · %llu samples",
                number(location.second), location.first, number(frame.count));
            if (span > 55.f) {
                char text[24]{};
                std::snprintf(text, sizeof(text), "0x%llX", number(location.second));
                draw->PushClipRect(origin, end, true);
                draw->AddText(ImVec2(origin.x + 3, origin.y + 2), IM_COL32_WHITE, text);
                draw->PopClipRect();
            }
            flame_level(frame, {origin.x, end.y}, span, depth + 1);
        }
        origin.x += span;
    }
}

void stacks(const DriverUsage& driver) {
    if (driver.stacks.empty()) { ImGui::TextDisabled("No matching CPU stacks. Use a stack-enabled capture."); return; }
    static bool bottom_up{};
    ImGui::Checkbox("Bottom-up (sample site first)", &bottom_up);
    ImGui::TextDisabled("Frame widths represent sampled stacks. This view shows frames within the selected image.");
    FlameNode root;
    std::size_t levels{};
    for (const auto& stack : driver.stacks) {
        root.count += stack.samples;
        levels = (std::max)(levels, stack.rvas.size());
        auto* current = &root;
        for (std::size_t i = 0; i < stack.rvas.size(); ++i) {
            const auto frame = bottom_up ? i : stack.rvas.size() - i - 1;
            current = &current->children[{stack.stamp, stack.rvas[frame]}];
            current->count += stack.samples;
        }
    }
    const auto origin = ImGui::GetCursorScreenPos();
    const auto width = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("##flame", ImVec2(width, static_cast<float>(levels) * 21.f));
    flame_level(root, origin, width, 0);
}

void anomalies(const DriverUsage& driver, const DriverReport& report) {
    static float dpc_us = 100.f, isr_us = 25.f;
    ImGui::SetNextItemWidth(130);
    ImGui::DragFloat("DPC threshold (us)", &dpc_us, 1.f, 1.f, 1e6f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(130);
    ImGui::DragFloat("ISR threshold (us)", &isr_us, 1.f, 1.f, 1e6f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    bool finding{};
    const auto check = [&](const DriverLatency& timing, float limit, const char* label) {
        if (!timing.timed || timing.maximum * 1e6 <= limit) return;
        finding = true;
        ImGui::Text("%s threshold exceeded · observed maximum %.2f us · threshold %.0f us",
            label, timing.maximum * 1e6, limit);
        ImGui::TextDisabled("ETW routine attribution. Interrupt elapsed time can include preemption.");
    };
    check(driver.dpc, dpc_us, "DPC");
    check(driver.isr, isr_us, "ISR");
    if (driver.pool.sustained_growth) {
        finding = true;
        ImGui::TextWrapped("Potential retention growth. Three consecutive ten-second windows had net allocation growth, "
            "with an attributed allocation outstanding for at least 30 seconds. Caching or workload growth may explain it.");
    }
    if (!finding) ImGui::TextDisabled("No threshold findings in the available measurements.");
    if (report.partial) ImGui::TextDisabled("Trace or correlation loss limits anomaly coverage.");
}

void hardware(const DriverUsage& driver) {
    if (driver.pmc_sources.empty()) ImGui::TextDisabled("No attributed hardware counter samples in this trace.");
    else {
        ImGui::TextDisabled("ETW hardware sample records by capture-local source ID.");
        for (const auto& [source, count] : driver.pmc_sources)
            ImGui::Text("Source %u  ·  %llu samples", unsigned(source), number(count));
    }
    static std::future<std::pair<DWORD, std::vector<HardwareSource>>> task;
    static std::vector<HardwareSource> sources;
    static std::optional<DWORD> status;
    if (task.valid() && task.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            auto [error, entries] = task.get();
            status = error;
            sources = std::move(entries);
        } catch (...) { status = ERROR_UNHANDLED_EXCEPTION; }
    }
    ImGui::BeginDisabled(task.valid());
    if (ImGui::Button("Query local counter capabilities")) task = std::async(std::launch::async, [] {
        std::vector<HardwareSource> available;
        const auto error = query_hardware_sources(available);
        return std::pair{error, std::move(available)};
    });
    ImGui::EndDisabled();
    if (status && *status) ImGui::TextDisabled("Local query unavailable. Windows status %lu.", static_cast<unsigned long>(*status));
    else if (status && sources.empty()) ImGui::TextDisabled("Windows reported no local hardware profile sources.");
    for (const auto& source : sources)
        ImGui::TextWrapped("%u  %s  [%u–%u]", source.id, source.name.c_str(),
            source.minimum_interval, source.maximum_interval);
}
}

void draw_driver_profile(const Snapshot& snapshot, const DriverUsage& driver, const std::wstring& image) {
    static Inspector view;
    view.use(driver, image, snapshot.trace.origin);
    const auto& report = snapshot.driver_profile;
    if (!ImGui::BeginTabBar("driver-profile")) return;
    if (ImGui::BeginTabItem("Overview")) {
        if (driver.lifecycle_uncertain) ImGui::TextDisabled("Image lifecycle uncertain after missing records");
        else if (driver.active || !driver.service_name.empty()) ImGui::Text("Loaded");
        else if (driver.image && driver.image->unload_seconds) ImGui::Text("Unloaded");
        else ImGui::TextDisabled("Load status unavailable");
        if (driver.image && !driver.image->rundown) {
            const auto end = driver.image->unload_seconds.value_or(report.observed_end);
            ImGui::Text("Observed uptime  %.3f s", (std::max)(0., end - driver.image->first_seconds));
        }
        ImGui::Text("Observation interval  %.3f to %.3f s", report.observed_start, report.observed_end);
        ImGui::TextDisabled("Session sample attribution  %llu kernel · %llu unassigned",
            number(report.kernel_samples), number(report.unassigned_samples));
        if (report.partial) ImGui::TextDisabled("Partial capture or correlation. Missing observations can change results.");
        if (driver.current_capacity) ImGui::Text("Current capacity estimate  %.3f%%", *driver.current_capacity);
        if (driver.session_samples) ImGui::Text("Exclusive samples  %llu", number(driver.session_samples));
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("CPU")) { cpu(driver, report); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Memory")) { memory(driver, report); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("I/O")) { io(driver, report); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("DPC and ISR")) {
        latency("DPC", driver.dpc);
        latency("ISR", driver.isr);
        if (report.observed_end > report.observed_start && (driver.dpc.count || driver.isr.count))
            ImGui::Text("Observed rates  %.2f DPC/s · %.2f ISR/s",
                driver.dpc.count / (report.observed_end - report.observed_start),
                driver.isr.count / (report.observed_end - report.observed_start));
        ImGui::TextDisabled("ETW interval elapsed time. Queue delay unavailable.");
        history(driver, true);
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Threads")) {
        if (driver.thread_ids.empty()) ImGui::TextDisabled("Sampled thread identities unavailable.");
        else ImGui::Text("%zu thread IDs observed at exclusive instruction sites", driver.thread_ids.size());
        ImGui::TextDisabled("Thread IDs can be reused. Wait and lock ownership are unavailable per driver.");
        if (ImGui::BeginChild("driver-thread-ids", ImVec2(0, 200), ImGuiChildFlags_Borders)) {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(driver.thread_ids.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                ImGui::Text("TID %u", driver.thread_ids[i]);
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Functions")) { view.functions(driver); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Call stacks")) { stacks(driver); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Timeline")) { view.timeline(snapshot, driver); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Driver information")) { view.identity(driver); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Anomalies")) { anomalies(driver, report); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Hardware")) { hardware(driver); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Coverage")) {
        ImGui::TextWrapped("Network — TCP/UDP and WFP observations are available in Network Activity. Per-driver packet ownership is unavailable.");
        ImGui::TextWrapped("Storage — disk and file records are available in the system trace. Per-driver byte attribution is unavailable.");
        field("SCM dependencies", driver.service_dependencies);
        ImGui::TextWrapped("Device objects, stacks, minifilter altitude and universal lock telemetry are unavailable.");
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

}
