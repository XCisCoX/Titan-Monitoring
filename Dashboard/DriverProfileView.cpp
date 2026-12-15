#include "Dashboard/DriverProfileView.hpp"
#include "Dashboard/DriverIdentity.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/Theme.hpp"
#include "Collector/SymbolEngine/Symbols.hpp"
#include "Collector/ETW/HardwareSources.hpp"

#include <imgui.h>
#include <implot.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <limits>
#include <ranges>
#include <set>
#include <tuple>

namespace titan::dashboard {
namespace {
constexpr auto table_style = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp |
    ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable |
    ImGuiTableFlags_BordersInnerH;

unsigned long long number(std::uint64_t value) { return static_cast<unsigned long long>(value); }

void field(const char* label, const std::string& value, bool technical = false) {
    ImGui::PushID(label);
    ImGui::TextDisabled("%s", label);
    if (ImGui::GetContentRegionAvail().x > 430.f * ui::scale()) ImGui::SameLine(156.f * ui::scale());
    if (value.empty()) ImGui::TextDisabled("Unavailable");
    else {
        if (technical) ImGui::PushFont(ui::monospace());
        ImGui::TextWrapped("%s", value.c_str());
        if (technical) ImGui::PopFont();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Right-click to copy this value.");
        if (ImGui::BeginPopupContextItem("Copy field")) {
            if (ImGui::MenuItem("Copy value")) ImGui::SetClipboardText(value.c_str());
            ImGui::EndPopup();
        }
    }
    ImGui::PopID();
}

float table_height(float preferred) {
    return std::clamp(ImGui::GetContentRegionAvail().y, 120.f * ui::scale(), preferred * ui::scale());
}

void percentiles(const Distribution& values, double scale, const char* unit) {
    ImGui::PushID(unit);
    const int columns = ImGui::GetContentRegionAvail().x > 560.f * ui::scale() ? 5 : 2;
    if (ImGui::BeginTable("percentiles", columns, ImGuiTableFlags_SizingStretchSame)) {
        constexpr std::array labels{"P50", "P90", "P95", "P99", "P99.9"};
        const std::array numbers{values.p50, values.p90, values.p95, values.p99, values.p999};
        for (std::size_t i = 0; i < labels.size(); ++i) {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", labels[i]);
            ImGui::PushFont(ui::monospace());
            ImGui::Text("%.3f %s", numbers[i] * scale, unit);
            ImGui::PopFont();
        }
        ImGui::EndTable();
    }
    ImGui::PopID();
}

void latency(const char* label, const DriverLatency& value) {
    ImGui::PushID(label);
    ImGui::SeparatorText(label);
    if (!value.count) ui::empty_state("No attributed records", "This capture does not provide a measurement for the selected image.");
    else ImGui::TextWrapped("%llu observed · %llu timed", number(value.count), number(value.timed));
    if (value.timed) ImGui::TextWrapped("Total %.3f ms · mean %.3f us · maximum %.3f us",
        value.total * 1000., value.total * 1e6 / value.timed, value.maximum * 1e6);
    if (value.recent) {
        ImGui::TextDisabled("%llu most recent timed records", number(value.recent_count));
        percentiles(*value.recent, 1e6, "us");
    }
    ImGui::PopID();
}

bool history(const DriverUsage& driver, bool interrupts, bool overview = false) {
    if (driver.history.empty() ||
        (!interrupts && !std::ranges::any_of(driver.history, &DriverCpuPoint::sample_coverage)) ||
        (interrupts && !driver.dpc.timed && !driver.isr.timed)) return false;
    std::array<double, 120> time{}, a{}, b{};
    const auto count = (std::min)(driver.history.size(), overview ? std::size_t{60} : time.size());
    const auto jump = driver.history.size() - count;
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    bool capacity{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto& point = driver.history[jump + i];
        time[i] = point.second + .5;
        if (interrupts) {
            a[i] = point.dpc_seconds ? point.dpc_seconds * 1000. : nan;
            b[i] = point.isr_seconds ? point.isr_seconds * 1000. : nan;
        } else {
            a[i] = point.capacity_percent.value_or(nan);
            capacity |= point.capacity_percent.has_value();
            b[i] = point.sample_coverage ? 100. * point.samples / point.delivered : nan;
        }
    }
    if (ImPlot::BeginPlot(interrupts ? "##interrupts" : "##cpu", ImVec2(-1, (overview ? 180.f : 200.f) * ui::scale()))) {
        ImPlot::SetupAxes(overview ? "Time relative to latest sample (s)" : "Trace time (s)", interrupts ? "Observed time (ms)" : "%");
        ImPlot::SetupLegend(ImPlotLocation_NorthWest, ImPlotLegendFlags_Horizontal);
        ImPlot::SetupAxisFormat(ImAxis_X1, "%.1f s");
        if (overview) {
            double peak{};
            const auto newest = time[count - 1];
            std::optional<double> first;
            for (std::size_t i = 0; i < count; ++i) {
                const double value = capacity ? a[i] : b[i];
                time[i] -= newest;
                if (std::isfinite(value)) {
                    if (!first) first = time[i];
                    peak = (std::max)(peak, value);
                }
            }
            ImPlot::SetupAxisLimits(ImAxis_X1, (std::min)(-4., first.value_or(time.front()) - .5), .5, ImPlotCond_Always);
            ImPlot::SetupAxisLimits(ImAxis_Y1, 0., std::clamp(peak * 1.20, .25, 100.), ImPlotCond_Always);
        }
        if (interrupts || capacity) {
            ImPlot::SetNextLineStyle(ui::colors().series[interrupts ? 3 : 0], 1.7f * ui::scale());
            ImPlot::PlotLine(interrupts ? "DPC" : "CPU estimate", time.data(), a.data(), static_cast<int>(count));
        }
        if (interrupts || !overview || !capacity) {
            ImPlot::SetNextLineStyle(ui::colors().series[interrupts ? 4 : 1], 1.7f * ui::scale());
            ImPlot::PlotLine(interrupts ? "ISR" : "Sample share", time.data(), b.data(), static_cast<int>(count));
        }
        ImPlot::EndPlot();
    }
    return true;
}

void cpu(const DriverUsage& driver, const DriverReport& report) {
    ui::badge("Sampled estimate", ui::Tone::info);
    if (driver.current_capacity)
        ImGui::TextWrapped("CPU usage  %.3f%% of system capacity · %u seconds of coverage",
            *driver.current_capacity, driver.capacity_window_seconds);
    else ImGui::TextDisabled("System capacity estimate unavailable for the current window");
    if (driver.sampled_window && report.delivered_samples) ImGui::TextWrapped(
        "Delivered sample share  %.3f%% · %llu / %llu records in %.0f s",
        100. * driver.samples / report.delivered_samples, number(driver.samples),
        number(report.delivered_samples), report.window_seconds);
    if (driver.session_samples) ImGui::Text("Exclusive coverage  %llu samples", number(driver.session_samples));
    if (driver.estimated_cpu_seconds) ImGui::Text("Estimated exclusive CPU time  %.5f CPU s", *driver.estimated_cpu_seconds);
    if (driver.inclusive_samples) ImGui::TextWrapped("Inclusive stack coverage  %llu samples · %llu matched driver leaf stacks",
        number(driver.inclusive_samples), number(driver.stack_samples));
    else ImGui::TextDisabled("Inclusive CPU coverage unavailable. Matching stacks are required.");
    if (driver.cpu_windows) {
        ImGui::Text("Retained one-second capacity estimates · mean %.3f%% · peak %.3f%%",
            driver.cpu_windows->mean, driver.cpu_windows->maximum);
        percentiles(*driver.cpu_windows, 1., "%");
    }
    ImGui::TextWrapped("Capacity uses recorded sample intervals and logical processor count. Sample share is a different denominator.");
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

std::string value_text(double value, const char* format) {
    char text[48]{};
    std::snprintf(text, sizeof(text), format, value);
    return text;
}

void overview_card(const char* label, const std::string& value, const std::string& context) {
    ImGui::TableNextColumn();
    const bool shown = ImGui::BeginChild(label, ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 3.4f), ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (shown) {
        ImGui::TextDisabled("%s", label);
        ImGui::PushFont(ui::monospace());
        ImGui::TextColored(ui::colors().text, "%s", value.c_str());
        ImGui::PopFont();
        ImGui::TextDisabled("%s", context.c_str());
    }
    ImGui::EndChild();
}

void overview(const DriverUsage& driver, const DriverReport& report, const DriverUsage* service) {
    const auto status = driver.lifecycle_uncertain ? "Status uncertain" :
        (driver.active || service ? "Loaded" : driver.image && driver.image->unload_seconds ? "Unloaded" : "Status unavailable");
    ui::badge(status, driver.lifecycle_uncertain ? ui::Tone::warning :
        driver.active || service ? ui::Tone::success : ui::Tone::neutral);
    if (service && !service->service_name.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("|  %s", service->service_name.c_str());
    }
    if (report.partial) {
        ImGui::SameLine();
        ui::badge("Partial capture", ui::Tone::warning);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Loss or correlation limits affected this trace.");
    }
    const auto cols = ImGui::GetContentRegionAvail().x >= 720.f * ui::scale() ? 4 : 2;
    if (ImGui::BeginTable("summary", cols, ImGuiTableFlags_SizingStretchSame)) {
        overview_card("CPU usage", driver.current_capacity
                ? (driver.current_capacity.value() > 0 && driver.current_capacity.value() < .01
                    ? "<0.01%" : value_text(*driver.current_capacity, "%.2f%%"))
                : "—",
            driver.current_capacity ? std::to_string(driver.capacity_window_seconds) + " s · sampled" : "Unavailable");
        overview_card("CPU samples", driver.sampled_window ? std::to_string(driver.samples) : "—",
            report.window_seconds > 0 ? value_text(report.window_seconds, "Window · %.0f s") : "Unavailable");
        const auto& pool = driver.pool;
        const auto has_pool = pool.allocations != 0;
        overview_card("Outstanding pool", has_pool ? value_text((pool.paged + pool.nonpaged + pool.other) / 1024., "%.1f KiB") : "—",
            has_pool ? "Stack-inferred" : "Unavailable");
        const auto p99 = driver.dpc.recent ? std::optional(driver.dpc.recent->p99)
            : driver.isr.recent ? std::optional(driver.isr.recent->p99) : std::nullopt;
        overview_card("Interrupt P99", p99 ? value_text(*p99 * 1e6, "%.1f µs") : "—",
            p99 ? (driver.dpc.recent ? "DPC duration" : "ISR duration") : "No timed events");
        ImGui::EndTable();
    }
    ImGui::SeparatorText("CPU history");
    if (!history(driver, false, true)) ImGui::TextDisabled("CPU activity will appear as samples arrive.");
    if (driver.estimated_cpu_seconds || driver.image) {
        ImGui::SeparatorText("Selected image");
        if (driver.image) ImGui::Text("Mapped size   %.2f MiB", driver.image->size / 1048576.);
        if (driver.estimated_cpu_seconds) ImGui::Text("Estimated CPU time   %.3f s", *driver.estimated_cpu_seconds);
        if (driver.image && !driver.image->rundown) {
            const auto end = driver.image->unload_seconds.value_or(report.observed_end);
            ImGui::Text("Observed uptime   %.2f s", (std::max)(0., end - driver.image->first_seconds));
        }
    }
}

void memory(const DriverUsage& driver, const DriverReport& report) {
    ui::badge("Stack-inferred ownership", ui::Tone::info);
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
    if (pool.allocations_per_second) {
        ImGui::Text("%.2f allocations/s · %.2f frees/s over %.0f s",
            *pool.allocations_per_second, *pool.frees_per_second, report.window_seconds);
        ImGui::Text("%.0f B/s allocated · %.0f B/s freed · %+.0f B/s net",
            *pool.allocated_per_second, *pool.freed_per_second, *pool.net_bytes_per_second);
    }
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
    if (!pool.recent_events.empty() && ImGui::BeginTable("pool-events", 6,
        table_style | ImGuiTableFlags_ScrollY, ImVec2(-1, table_height(240)))) {
        constexpr std::array names{"Time (s)", "Operation", "Bytes", "Tag", "Allocating RVA", "Lifetime (s)"};
        for (const auto* name : names) ImGui::TableSetupColumn(name);
        ImGui::TableHeadersRow();
        for (const auto& event : pool.recent_events | std::views::reverse) {
            ImGui::TableNextColumn(); ImGui::Text("%.6f", event.seconds);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(event.allocation ? "Allocation" : "Matched free");
            ImGui::TableNextColumn(); ImGui::Text("%llu", number(event.bytes));
            ImGui::TableNextColumn(); ImGui::Text("%08X", event.tag);
            ImGui::TableNextColumn(); ImGui::Text("0x%llX", number(event.caller_rva));
            ImGui::TableNextColumn();
            if (event.lifetime) ImGui::Text("%.6f", *event.lifetime);
            else ImGui::TextDisabled("—");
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
    void use(const DriverUsage& driver, const std::wstring& path, std::int64_t origin,
             const DriverUsage* service) {
        const auto stamp = driver.image ? driver.image->stamp : 0;
        const std::string_view service_name = service ? service->service_name : std::string_view{};
        if (path == path_ && stamp == stamp_ && driver.path == driver_ && origin == origin_ && service_name == service_) return;
        service_ = service_name;
        driver_ = driver.path;
        origin_ = origin;
        path_ = path;
        stamp_ = stamp;
        ++generation_;
        identity_ = {};
        symbols_.clear();
        identity_checked_ = false;
        paused_ = false;
        timeline_total_ = std::numeric_limits<std::uint64_t>::max();
        timeline_.clear();
        range_seconds_ = 0;
        minimum_duration_ = 0;
        export_status_.clear();
        bookmarked_.clear();
    }

    void identity(const DriverUsage& driver, const DriverUsage* service) {
        if (image_task_.valid() && image_task_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto [generation, image] = image_task_.get();
                if (generation == generation_) { identity_ = std::move(image); identity_checked_ = true; }
            } catch (...) { identity_checked_ = true; }
        }
        if (!image_task_.valid() && (!path_.empty() || !service_.empty()) && !identity_checked_) {
            image_task_ = std::async(std::launch::async, [path = path_, trace = driver.image, generation = generation_,
                    name = service_] {
                return std::pair{generation, inspect_driver_image(path, trace, name)};
            });
        }
        field("Image path", driver.path, true);
        field("SCM service", service ? service->service_name : std::string{});
        field("Service name in SCM", service ? service->service_display : std::string{});
        field("SCM dependencies", service ? service->service_dependencies : std::string{});
        field("Minifilter altitude", identity_.minifilter_altitude);
        if (service && service->service_type) ImGui::Text("Service type  0x%X", unsigned(*service->service_type));
        if (service && service->start_type) {
            constexpr std::array names{"Boot", "System", "Automatic", "Demand", "Disabled"};
            const auto code = *service->start_type;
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
            field("SHA-256", identity_.sha256, true);
            field("Signature", identity_.signature);
            field("Signer", identity_.subject);
            field("Issuer", identity_.issuer);
            field("PDB reference", identity_.pdb, true);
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
        if (driver.hotspots.empty()) {
            ui::empty_state("No sampled instruction sites", "Collect CPU samples to investigate functions within this image.");
            return;
        }
        ImGui::TextDisabled("Filter RVA or symbol");
        search_.Draw("##driver-function-filter", ImGui::GetContentRegionAvail().x);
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
        ui::badge("Sampled instruction sites", ui::Tone::info);
        ImGui::TextWrapped("Exclusive counts identify instruction sites in this image. Inclusive counts require matching stack records.");
        if (driver.dropped_detail) ImGui::TextDisabled("%llu detail records exceeded a retention limit.",
            number(driver.dropped_detail));
        std::vector<const DriverHotspot*> order;
        for (const auto& point : driver.hotspots) order.push_back(&point);
        std::ranges::sort(order, [](const auto* a, const auto* b) {
            return std::tie(a->exclusive, a->inclusive, a->rva) > std::tie(b->exclusive, b->inclusive, b->rva);
        });
        if (ImGui::BeginTable("functions", 5, table_style | ImGuiTableFlags_ScrollY, ImVec2(-1, table_height(360)))) {
            ImGui::TableSetupColumn("RVA"); ImGui::TableSetupColumn("PE stamp");
            ImGui::TableSetupColumn("Exclusive"); ImGui::TableSetupColumn("Inclusive"); ImGui::TableSetupColumn("Symbol");
            ImGui::TableHeadersRow();
            for (const auto* point : order) {
                char offset[24]{};
                std::snprintf(offset, sizeof(offset), "0x%llX", number(point->rva));
                const auto symbol = symbols_.find({point->stamp, point->size, point->rva});
                const auto name = symbol == symbols_.end() ? "" : symbol->second.name.c_str();
                if (!search_.PassFilter(offset) && (!*name || !search_.PassFilter(name))) continue;
                ImGui::PushID(static_cast<int>(point->stamp));
                ImGui::PushID(offset);
                ImGui::TableNextColumn();
                ImGui::PushFont(ui::monospace());
                ImGui::TextUnformatted(offset);
                ImGui::PopFont();
                if (ImGui::BeginPopupContextItem("Copy RVA")) {
                    if (ImGui::MenuItem("Copy RVA")) ImGui::SetClipboardText(offset);
                    ImGui::EndPopup();
                }
                ImGui::TableNextColumn(); ImGui::Text("%08X", point->stamp);
                ImGui::TableNextColumn(); ImGui::Text("%llu", number(point->exclusive));
                ImGui::TableNextColumn();
                if (driver.inclusive_samples) ImGui::Text("%llu", number(point->inclusive));
                else ImGui::TextDisabled("Unavailable");
                ImGui::TableNextColumn();
                if (*name) ImGui::Text("%s + 0x%llX%s", name, number(symbol->second.displacement),
                    symbol->second.export_only ? " (export)" : "");
                else ImGui::TextDisabled("Unresolved");
                ImGui::PopID();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    void timeline(const Snapshot& snapshot, const DriverUsage& driver) {
        if (!paused_ && (timeline_total_ != snapshot.total || timeline_finished_ != snapshot.finished)) {
            timeline_ = timeline_rows(snapshot, driver);
            timeline_total_ = snapshot.total;
            timeline_finished_ = snapshot.finished;
        }
        if (ImGui::Button(paused_ ? "Resume view" : "Pause view")) {
            paused_ = !paused_;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pause presentation only. Collection continues.");
        ImGui::SameLine();
        ImGui::Checkbox("Bookmarks only", &only_marked_);
        ImGui::TextDisabled("Filter kind, ID, RVA or provenance");
        timeline_filter_.Draw("##driver-timeline-filter", ImGui::GetContentRegionAvail().x);
        const auto& rows = timeline_;
        if (rows.empty()) { ui::empty_state("No attributable retained events", "The current capture has no retained events associated with this image."); return; }
        ImGui::SetNextItemWidth(125.f * ui::scale());
        ImGui::DragFloat("Latest seconds", &range_seconds_, .25f, 0.f, 1e6f, "%.2f",
                         ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Use zero for the entire retained interval.");
        if (ImGui::GetContentRegionAvail().x > 280.f * ui::scale()) ImGui::SameLine();
        ImGui::SetNextItemWidth(125.f * ui::scale());
        ImGui::DragFloat("Min duration (us)", &minimum_duration_, 1.f, 0.f, 1e9f, "%.1f",
                         ImGuiSliderFlags_AlwaysClamp);
        const auto included = [&](const TimelineRow& row) {
            return (!only_marked_ || bookmarked_.contains(row.id)) &&
                (!range_seconds_ || row.event.seconds >= rows.front().event.seconds - range_seconds_) &&
                (!minimum_duration_ || (row.event.has_duration && row.event.duration_seconds * 1e6 >= minimum_duration_)) &&
                timeline_filter_.PassFilter(row.search.c_str());
        };
        if (ImGui::Button("Export filtered timeline CSV…")) {
            if (const auto path = choose_file(GetActiveWindow(), FileDialog::export_csv)) {
                std::ofstream file(std::filesystem::path(*path), std::ios::binary);
                file << std::setprecision(17) << "seconds,event,cpu,pid,tid,duration_seconds,image_rva,provenance\n";
                for (const auto& row : rows) if (included(row)) {
                    const auto& event = row.event;
                    file << event.seconds << ',' << kind_name(event.kind) << ',';
                    if (event.cpu != unknown_id) file << event.cpu;
                    file << ',';
                    if (event.pid != unknown_id) file << event.pid;
                    file << ',';
                    if (event.tid != unknown_id) file << event.tid;
                    file << ',';
                    if (event.has_duration) file << event.duration_seconds;
                    file << ',';
                    if (row.rva) file << *row.rva;
                    file << ',' << row.provenance << '\n';
                }
                file.close();
                export_status_ = file ? "Timeline exported." : "Windows did not complete the timeline export.";
            }
        }
        if (!export_status_.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", export_status_.c_str()); }
        ImGui::TextDisabled("%zu retained matches · covering %.3f to %.3f s", rows.size(),
            rows.back().event.seconds, rows.front().event.seconds);
        if (!ImGui::BeginTable("driver-timeline", 6, table_style | ImGuiTableFlags_ScrollY, ImVec2(-1, table_height(360)))) return;
        ImGui::TableSetupColumn("Bookmark"); ImGui::TableSetupColumn("Time (s)");
        ImGui::TableSetupColumn("Event"); ImGui::TableSetupColumn("CPU");
        ImGui::TableSetupColumn("PID / TID"); ImGui::TableSetupColumn("Duration");
        ImGui::TableHeadersRow();
        for (const auto& row : rows) {
            const auto& event = row.event;
            if (!included(row)) continue;
            bool bookmarked = bookmarked_.contains(row.id);
            ImGui::PushID(&row);
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##bookmark", &bookmarked)) {
                if (bookmarked && bookmarked_.size() < 512) bookmarked_.insert(row.id);
                if (!bookmarked) bookmarked_.erase(row.id);
            }
            ImGui::TableNextColumn(); ImGui::Text("%.6f", event.seconds);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(kind_name(event.kind));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", row.search.c_str());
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
        if (ImGui::BeginChild(title, ImVec2(0, 170.f * ui::scale()), ImGuiChildFlags_Borders)) {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(values.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                ImGui::TextUnformatted(values[i].c_str());
        }
        ImGui::EndChild();
        ImGui::TreePop();
    }

    struct TimelineRow {
        std::uint64_t id;
        Event event;
        std::optional<std::uint64_t> rva;
        const char* provenance;
        std::string search;
    };
    static std::vector<TimelineRow> timeline_rows(const Snapshot& snapshot, const DriverUsage& driver) {
        std::vector<TimelineRow> result;
        for (auto it = snapshot.rows.rbegin(); it != snapshot.rows.rend() && result.size() < 384; ++it) {
            const auto& event = it->event;
            if (it->observation.module == driver.path ||
                ((event.kind == Kind::image_load || event.kind == Kind::image_unload) &&
                 event.pid == 0 && event.name == driver.path)) {
                auto copy = event;
                copy.frames.clear();
                const auto offset = it->observation.module_size > it->observation.module_rva
                    ? std::optional(it->observation.module_rva) : std::nullopt;
                const auto quality = event.source_flags & reconciled_image_flag ? "Inventory observation" : record_quality(event);
                result.push_back({it->id, std::move(copy), offset, quality, {}});
            }
        }
        std::uint64_t pool_id = 1ull << 63;
        for (const auto& pool : driver.pool.recent_events) {
            Event event;
            event.kind = pool.allocation ? Kind::pool_allocate : Kind::pool_free;
            event.raw = pool.raw;
            event.seconds = pool.seconds;
            event.cpu = pool.cpu;
            event.tid = pool.tid;
            // Use an ID derived from the recorded event so bookmarks survive later snapshots.
            const auto stable = pool_id | ((static_cast<std::uint64_t>(pool.raw) << 1 |
                static_cast<std::uint64_t>(pool.allocation)) & (pool_id - 1));
            result.push_back({stable, std::move(event), pool.caller_rva,
                pool.allocation ? "Stack-inferred" : "Correlated free", {}});
        }
        std::ranges::sort(result, [](const auto& left, const auto& right) {
            return std::tie(left.event.seconds, left.id) > std::tie(right.event.seconds, right.id);
        });
        for (auto& row : result) {
            const auto& event = row.event;
            char info[192]{};
            std::snprintf(info, std::size(info), "%s · %s", kind_name(event.kind), row.provenance);
            row.search = info;
            if (event.cpu != unknown_id) row.search += " CPU " + std::to_string(event.cpu);
            if (event.pid != unknown_id) row.search += " PID " + std::to_string(event.pid);
            if (event.tid != unknown_id) row.search += " TID " + std::to_string(event.tid);
            if (row.rva) {
                std::snprintf(info, std::size(info), " RVA 0x%llX", number(*row.rva));
                row.search += info;
            }
        }
        return result;
    }
    std::wstring path_;
    std::string driver_;
    std::string service_;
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
    std::vector<TimelineRow> timeline_;
    std::uint64_t timeline_total_{};
    bool timeline_finished_{};
    float range_seconds_{}, minimum_duration_{};
    std::string export_status_;
};

struct FlameNode {
    std::uint64_t count{};
    std::map<std::pair<std::uint32_t, std::uint64_t>, FlameNode> children;
};

void flame_level(const FlameNode& root, ImVec2 origin, float width, unsigned depth) {
    if (width < 2.f * ui::scale() || !root.count || depth >= 16) return;
    auto* draw = ImGui::GetWindowDrawList();
    for (const auto& [location, frame] : root.children) {
        const float span = width * static_cast<float>(double(frame.count) / root.count);
        const ImVec2 end{origin.x + span, origin.y + 22.f * ui::scale()};
        const auto& color = ui::colors().series[(location.second >> 3) % ui::colors().series.size()];
        const auto& surface = ui::colors().surface;
        const ImVec4 fill{surface.x + (color.x - surface.x) * .28f,
                          surface.y + (color.y - surface.y) * .28f,
                          surface.z + (color.z - surface.z) * .28f, 1};
        if (span >= 2.f * ui::scale()) {
            draw->AddRectFilled(origin, ImVec2(end.x - ui::scale(), end.y - ui::scale()),
                ImGui::GetColorU32(fill));
            if (ImGui::IsMouseHoveringRect(origin, end)) ImGui::SetTooltip("RVA 0x%llX · stamp %08X · %llu samples",
                number(location.second), location.first, number(frame.count));
            if (span > 55.f * ui::scale()) {
                char text[24]{};
                std::snprintf(text, sizeof(text), "0x%llX", number(location.second));
                draw->PushClipRect(origin, end, true);
                draw->AddText(ImVec2(origin.x + 3.f * ui::scale(), origin.y + 2.f * ui::scale()),
                    ImGui::GetColorU32(ui::colors().text), text);
                draw->PopClipRect();
            }
            flame_level(frame, {origin.x, end.y}, span, depth + 1);
        }
        origin.x += span;
    }
}

void stacks(const DriverUsage& driver) {
    if (driver.stacks.empty()) {
        ui::empty_state("No matching CPU stacks", "Use a stack-enabled capture to inspect sampled call paths within this image.");
        return;
    }
    static bool bottom_up{};
    ImGui::Checkbox("Bottom-up (sample site first)", &bottom_up);
    ui::badge("Sampled call paths", ui::Tone::info);
    ImGui::TextWrapped("Frame widths represent sampled stacks within the selected image. They do not measure invocation counts or exact execution time.");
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
    ImGui::InvisibleButton("##flame", ImVec2(width, static_cast<float>((std::min)(levels, std::size_t{16})) * 22.f * ui::scale()));
    flame_level(root, origin, width, 0);
}

void anomalies(const DriverUsage& driver, const DriverReport& report) {
    static float dpc_us = 100.f, isr_us = 25.f;
    ImGui::SetNextItemWidth(130.f * ui::scale());
    ImGui::DragFloat("DPC threshold (us)", &dpc_us, 1.f, 1.f, 1e6f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(130.f * ui::scale());
    ImGui::DragFloat("ISR threshold (us)", &isr_us, 1.f, 1.f, 1e6f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    bool finding{};
    const auto check = [&](const DriverLatency& timing, float limit, const char* label) {
        if (!timing.timed || timing.maximum * 1e6 <= limit) return;
        finding = true;
        ImGui::Text("%s threshold exceeded · observed maximum %.2f us · threshold %.0f us",
            label, timing.maximum * 1e6, limit);
        if (timing.maximum_seconds) ImGui::Text("Trace time %.6f s", *timing.maximum_seconds);
        if (timing.maximum_rva) ImGui::Text("Routine RVA 0x%llX", number(*timing.maximum_rva));
        if (timing.maximum_cpu != unknown_id) ImGui::Text("ETW CPU %u", timing.maximum_cpu);
        ImGui::TextDisabled("ETW routine attribution. Interrupt elapsed time can include preemption.");
    };
    check(driver.dpc, dpc_us, "DPC");
    check(driver.isr, isr_us, "ISR");
    if (driver.pool.sustained_growth) {
        finding = true;
        ImGui::TextWrapped("Potential retention growth. Three consecutive ten-second windows had net allocation growth, "
            "with an attributed allocation outstanding for at least 30 seconds. Caching or workload growth may explain it.");
    }
    if (!report.partial && driver.history.size() >= 16) {
        std::vector<double> baseline;
        const auto& latest = driver.history.back();
        for (auto it = driver.history.begin(); it != std::prev(driver.history.end()); ++it)
            if (it->capacity_percent) baseline.push_back(*it->capacity_percent);
        if (latest.capacity_percent && baseline.size() >= 15) {
            const auto stats = distribution(baseline);
            if (stats) {
                for (auto& sample : baseline) sample = std::abs(sample - stats->p50);
                const auto deviation = distribution(std::move(baseline));
                const auto threshold = stats->p50 + (std::max)(1., 6 * deviation->p50);
                if (*latest.capacity_percent >= threshold) {
                    finding = true;
                    ImGui::Text("CPU spike at %.0f s · estimated %.2f%% · rolling median %.2f%% · threshold %.2f%%",
                        latest.second, *latest.capacity_percent, stats->p50, threshold);
                    ImGui::TextWrapped("Sampled estimate. Check workload changes and Performance > Functions for observed sites.");
                }
            }
        }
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

void interrupt_details(const DriverUsage& driver, const DriverReport& report) {
    latency("DPC", driver.dpc);
    latency("ISR", driver.isr);
    const auto duration = report.observed_end - report.observed_start;
    if (duration > 0) {
        if (driver.dpc.count) ImGui::Text("Observed DPC rate  %.2f/s", driver.dpc.count / duration);
        if (driver.isr.count) ImGui::Text("Observed ISR rate  %.2f/s", driver.isr.count / duration);
    }
    ImGui::TextDisabled("ETW interval elapsed time. Queue delay unavailable.");
    history(driver, true);
    if (!driver.interrupt_routines.empty() && ImGui::BeginTable("interrupt-routines", 5,
            table_style | ImGuiTableFlags_ScrollY, ImVec2(-1, table_height(220)))) {
        for (const auto* name : {"Kind", "Routine RVA", "PE stamp", "Occurrences", "Elapsed (ms)"})
            ImGui::TableSetupColumn(name);
        ImGui::TableHeadersRow();
        for (const auto& routine : driver.interrupt_routines) {
            ImGui::TableNextColumn(); ImGui::TextUnformatted(routine.dpc ? "DPC" : "ISR");
            ImGui::TableNextColumn(); ImGui::Text("0x%llX", number(routine.rva));
            ImGui::TableNextColumn(); ImGui::Text("%08X", routine.stamp);
            ImGui::TableNextColumn(); ImGui::Text("%llu", number(routine.events));
            ImGui::TableNextColumn();
            if (routine.timed) ImGui::Text("%.3f", routine.seconds * 1000.);
            else ImGui::TextDisabled("Unavailable");
        }
        ImGui::EndTable();
    }
    if (!driver.interrupt_processors.empty() && ImGui::BeginTable("interrupt-processors", 3, table_style)) {
        for (const auto* name : {"ETW CPU", "DPC elapsed (ms)", "ISR elapsed (ms)"}) ImGui::TableSetupColumn(name);
        ImGui::TableHeadersRow();
        for (const auto& [cpu, time] : driver.interrupt_processors) {
            ImGui::TableNextColumn(); ImGui::Text("%u", cpu);
            for (const auto elapsed : time) {
                ImGui::TableNextColumn();
                if (elapsed) ImGui::Text("%.3f", elapsed * 1000.);
                else ImGui::TextDisabled("—");
            }
        }
        ImGui::EndTable();
    }
}

void storage_context(const Snapshot& snapshot) {
    ui::badge("System context", ui::Tone::neutral);
    ImGui::TextWrapped("Per-driver storage throughput, queue depth, minifilter callback cost and I/O status are unavailable.");
    if (snapshot.disks.empty() || !snapshot.counts[static_cast<std::size_t>(Track::storage)]) {
        ImGui::TextDisabled("No system disk transfers were observed in this capture.");
        return;
    }
    std::vector<double> times, read, write;
    for (const auto& point : snapshot.disks) {
        times.push_back(point.midpoint);
        read.push_back(point.read_bytes_per_second / 1048576.);
        write.push_back(point.write_bytes_per_second / 1048576.);
    }
    if (ImPlot::BeginPlot("Observed system disk throughput", ImVec2(-1, 200.f * ui::scale()))) {
        ImPlot::SetupAxes("Trace time (s)", "MiB/s");
        ImPlot::SetupLegend(ImPlotLocation_NorthWest, ImPlotLegendFlags_Horizontal);
        ImPlot::SetupAxisFormat(ImAxis_X1, "%.1f s");
        ImPlot::SetNextLineStyle(ui::colors().series[2], 1.7f * ui::scale());
        ImPlot::PlotLine("Reads", times.data(), read.data(), static_cast<int>(times.size()));
        ImPlot::SetNextLineStyle(ui::colors().series[3], 1.7f * ui::scale());
        ImPlot::PlotLine("Writes", times.data(), write.data(), static_cast<int>(times.size()));
        ImPlot::EndPlot();
    }
}

void network_context(const Snapshot& snapshot) {
    ui::badge("System context", ui::Tone::neutral);
    ImGui::TextWrapped("These TCP/UDP byte records describe the system. Filter and interface ownership are unavailable here.");
    if (snapshot.network.empty()) { ImGui::TextDisabled("No retained network transfers."); return; }
    std::uint64_t received{}, sent{};
    const auto start = (std::max)(snapshot.network_retained_from, snapshot.last - 60.);
    bool observed{};
    for (const auto& event : snapshot.network) if (event.seconds >= start) {
        observed = true;
        if (event.incoming) received += event.bytes;
        else sent += event.bytes;
    }
    if (observed) ImGui::Text("Retained interval  %.2f to %.2f s · %llu B receive · %llu B send",
        start, snapshot.last, number(received), number(sent));
}
}

void draw_driver_profile(const Snapshot& snapshot, const DriverUsage& driver, const std::wstring& image,
                         const DriverUsage* service) {
    static Inspector view;
    view.use(driver, image, snapshot.trace.origin, service);
    const auto& report = snapshot.driver_profile;
    constexpr std::array sections{"Overview", "Performance", "Memory", "I/O", "Timeline", "Metadata", "Measurement details"};
    const auto section_id = ImGui::GetID("driver-investigation-section");
    int section = ImGui::GetStateStorage()->GetInt(section_id, 0);
    ImGui::TextDisabled("Investigation");
    ImGui::SetNextItemWidth((std::min)(ImGui::GetContentRegionAvail().x, 280.f * ui::scale()));
    if (ImGui::Combo("##driver-investigation-section", &section, sections.data(), static_cast<int>(sections.size())))
        ImGui::GetStateStorage()->SetInt(section_id, section);
    ImGui::Spacing();
    if (report.partial) {
        ui::badge("Partial capture", ui::Tone::warning);
        ImGui::TextWrapped("Loss or correlation limits affected this trace. Values cover delivered and attributable observations.");
    }
    switch (section) {
    case 0:
        overview(driver, report, service);
        break;
    case 1:
        if (ImGui::BeginTabBar("driver-performance", ImGuiTabBarFlags_FittingPolicyScroll)) {
            if (ImGui::BeginTabItem("CPU")) { cpu(driver, report); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("DPC and ISR")) { interrupt_details(driver, report); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Functions")) { view.functions(driver); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Call stacks")) { stacks(driver); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Threads")) {
                ui::badge("Sampled identity", ui::Tone::info);
                if (driver.thread_ids.empty()) ui::empty_state("No sampled thread identities", "No exclusive instruction samples identify a thread in this image.");
                else ImGui::TextWrapped("%zu thread IDs observed at exclusive instruction sites", driver.thread_ids.size());
                ImGui::TextWrapped("Thread IDs can be reused. Wait and lock ownership are unavailable per driver.");
                if (ImGui::BeginChild("driver-thread-ids", ImVec2(0, table_height(240)), ImGuiChildFlags_Borders)) {
                    ImGui::PushFont(ui::monospace());
                    ImGuiListClipper clipper;
                    clipper.Begin(static_cast<int>(driver.thread_ids.size()));
                    while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                        ImGui::Text("TID %u", driver.thread_ids[i]);
                    ImGui::PopFont();
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Hardware")) { hardware(driver); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
        break;
    case 2:
        memory(driver, report);
        break;
    case 3:
        if (ImGui::BeginTabBar("driver-io", ImGuiTabBarFlags_FittingPolicyScroll)) {
            if (ImGui::BeginTabItem("IRP dispatch")) { io(driver, report); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Network context")) { network_context(snapshot); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Storage context")) { storage_context(snapshot); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
        break;
    case 4:
        view.timeline(snapshot, driver);
        break;
    case 5:
        if (ImGui::BeginTabBar("driver-metadata", ImGuiTabBarFlags_FittingPolicyScroll)) {
            if (ImGui::BeginTabItem("Information")) { view.identity(driver, service); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Dependencies")) {
                field("SCM dependencies", service ? service->service_dependencies : std::string{});
                ImGui::TextWrapped("Device object and device stack associations are unavailable.");
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        break;
    default:
        ui::section_heading("Measurement details", "Interpret each value using its source and coverage.");
        if (ImGui::BeginTable("driver-measurement-sources", 2, table_style)) {
            ImGui::TableSetupColumn("Measurement");
            ImGui::TableSetupColumn("Source and limitation");
            ImGui::TableHeadersRow();
            constexpr std::array<std::pair<const char*, const char*>, 6> methods{{
                {"CPU capacity", "Sampled estimate from ETW intervals and processor count."},
                {"Sample share", "This image's exclusive samples divided by delivered samples."},
                {"Pool ownership", "Inferred from allocation stacks; only observed allocations are tracked."},
                {"DPC / ISR", "Attributed ETW routine elapsed time; preemption may contribute."},
                {"IRP dispatch", "Matched dispatch call/return wall time; completion and throughput unavailable."},
                {"Network / storage", "System context; no per-driver ownership is claimed."}
            }};
            for (const auto& [label, detail] : methods) {
                ImGui::TableNextColumn(); ImGui::TextWrapped("%s", label);
                ImGui::TableNextColumn(); ImGui::TextWrapped("%s", detail);
            }
            ImGui::EndTable();
        }
        ImGui::SeparatorText("Threshold findings");
        anomalies(driver, report);
        break;
    }
}

}
