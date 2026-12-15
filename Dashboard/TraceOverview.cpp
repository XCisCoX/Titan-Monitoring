#include "Dashboard/TraceOverview.hpp"
#include "Dashboard/Theme.hpp"
#include <imgui.h>
#include <implot.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace titan::dashboard {
namespace {
struct Lane {
    Track track;
    const char* text;
    std::size_t color;
};
struct RowGroup {
    const char* title;
    std::array<Lane, 3> lanes;
};
constexpr RowGroup groups[] = {
    {"CPU and scheduling", {{{Track::scheduler, "Scheduler", 0},
                             {Track::profile, "CPU samples", 1},
                             {Track::interrupt, "Interrupts and DPCs", 3}}}},
    {"I/O activity", {{{Track::storage, "Physical disk", 2},
                       {Track::files, "File I/O", 1},
                       {Track::network, "Network", 5}}}},
    {"Process and driver activity", {{{Track::process, "Process and image", 0},
                                      {Track::driver, "Driver callbacks", 6},
                                      {Track::memory, "Memory events", 3}}}},
    {"Other events and integrity", {{{Track::other, "Other providers", 5},
                                    {Track::integrity, "Trace loss markers", 4},
                                    {Track::count, nullptr, 0}}}}
};

ImVec4 lane_color(const Lane& lane) { return ui::colors().series[lane.color]; }

void chart_row(const Snapshot& snapshot, const RowGroup& group, double low, double high, float height) {
    std::array<std::uint64_t,3> counts{};
    std::array<std::vector<double>,3> readings;
    std::vector<double> times;
    double peak{};
    for (const auto& bin : snapshot.buckets) {
        if (bin.midpoint < low || bin.midpoint > high) continue;
        times.push_back(bin.midpoint);
        for (std::size_t i = 0; i < group.lanes.size(); ++i) {
            const auto count = group.lanes[i].text ? bin.counts[static_cast<std::size_t>(group.lanes[i].track)] : 0;
            counts[i] += count;
            const auto rate = static_cast<double>(count) / snapshot.bucket_width;
            readings[i].push_back(rate);
            peak = std::max(peak, rate);
        }
    }

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.f * ui::scale(), 8.f * ui::scale()));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.f * ui::scale(), 2.f * ui::scale()));
    ImGui::BeginChild("summary", ImVec2(0, height), ImGuiChildFlags_Borders|ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::SetWindowFontScale(1.11f);
    ImGui::TextUnformatted(group.title);
    ImGui::SetWindowFontScale(1.f);
    ImGui::Spacing();
    for (std::size_t i = 0; i < group.lanes.size(); ++i) {
        const auto& lane = group.lanes[i];
        if (!lane.text) continue;
        ImGui::TextColored(lane_color(lane), "%s", lane.text);
        ImGui::SameLine();
        ImGui::TextDisabled("%llu", static_cast<unsigned long long>(counts[i]));
    }
    const auto count = counts[0] + counts[1] + counts[2];
    if (count) {
        const auto begin = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        double offset{};
        auto* draw = ImGui::GetWindowDrawList();
        const float y = begin.y + 4;
        for (std::size_t i = 0; i < group.lanes.size(); ++i) {
            const auto end = offset + static_cast<double>(counts[i]) / static_cast<double>(count);
            if (end > offset) draw->AddRectFilled({begin.x + width * static_cast<float>(offset), y},
                {begin.x + width * static_cast<float>(end), y + 6.f},
                ImGui::ColorConvertFloat4ToU32(lane_color(group.lanes[i])));
            offset = end;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);

    ImGui::TableNextColumn();
    if (ImPlot::BeginPlot("##overview-lane", ImVec2(-1, height), ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect)) {
        ImPlot::SetupAxes(nullptr, "Events/s", ImPlotAxisFlags_Lock | ImPlotAxisFlags_NoHighlight,
                          ImPlotAxisFlags_Lock | ImPlotAxisFlags_NoHighlight);
        ImPlot::SetupAxesLimits(low, high, 0., std::max(1., peak * 1.15), ImPlotCond_Always);
        ImPlot::SetupAxisFormat(ImAxis_X1, "%.1f s");
        ImPlot::SetupLegend(ImPlotLocation_NorthWest, ImPlotLegendFlags_Horizontal);
        const auto n = static_cast<int>(times.size());
        for (std::size_t i = 0; i < group.lanes.size(); ++i) {
            if (!counts[i]) continue;
            const auto& lane = group.lanes[i];
            if (i == 0) {
                auto fill = lane_color(lane); fill.w = .14f;
                ImPlot::SetNextFillStyle(fill);
                ImPlot::PlotShaded(lane.text, times.data(), readings[i].data(), n, 0.0);
            }
            ImPlot::SetNextLineStyle(lane_color(lane), 1.7f);
            ImPlot::PlotLine(lane.text, times.data(), readings[i].data(), n);
        }
        ImPlot::EndPlot();
    }
}
}

void draw_trace_overview(const Snapshot& snapshot, bool recent) {
    if (snapshot.buckets.empty() || !(snapshot.bucket_width > 0.)) {
        ui::empty_state("Waiting for trace events", "Connect to live capture or open a supported ETL/archive recording. Event counts are not resource utilization.");
        return;
    }
    ui::badge(snapshot.finished ? "Historical capture" : "Live event source", snapshot.finished ? ui::Tone::neutral : ui::Tone::success);
    ImGui::SameLine();
    ImGui::TextDisabled("%llu delivered · %zu retained records", static_cast<unsigned long long>(snapshot.total), snapshot.rows.size());
    ImGui::SameLine();
    ImGui::TextDisabled("·  events per second · %s · %.3g s aggregation", recent ? "latest minute" : "full capture",
                        snapshot.bucket_width);
    const double high = std::max(snapshot.last + snapshot.bucket_width * .5, snapshot.first + .05);
    const double low = recent ? std::max(snapshot.first - snapshot.bucket_width * .5, high - 60.) :
                                snapshot.first - snapshot.bucket_width * .5;
    if (snapshot.trace.events_lost || snapshot.trace.buffers_lost || snapshot.trace.live_delivery_lost)
        ui::badge("Partial capture · charts summarize delivered events", ui::Tone::warning);
    if (snapshot.evicted) ImGui::TextDisabled("Older detailed records were evicted; aggregated event history remains bounded.");
    // Each summary/plot pair is one row of a two-column table. Reserve the
    // per-row item spacing so the final row cannot push the workspace into a
    // scrollbar when the page already fits. The summary card needs room for a
    // title, three lane counts and the distribution bar before it would scroll.
    const float row_gap = ImGui::GetStyle().ItemSpacing.y + 2.f * ui::scale();
    const float available = (std::max)(380.f * ui::scale(), ImGui::GetContentRegionAvail().y - row_gap * static_cast<float>(std::size(groups)));
    const auto height = std::clamp(available / static_cast<float>(std::size(groups)),
        104.f * ui::scale(), 180.f * ui::scale());
    const bool aligned = ImPlot::BeginAlignedPlots("trace-alignment");
    if (ImGui::BeginTable("trace-overview", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings)) {
        ImGui::TableSetupColumn("Summary", ImGuiTableColumnFlags_WidthFixed, std::clamp(ImGui::GetContentRegionAvail().x * .23f, 160.f * ui::scale(), 265.f * ui::scale()));
        ImGui::TableSetupColumn("Timeline", ImGuiTableColumnFlags_WidthStretch, 1.f);
        for (int i = 0; i < std::size(groups); ++i) {
            ImGui::PushID(i);
            chart_row(snapshot, groups[i], low, high, height);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (aligned) ImPlot::EndAlignedPlots();
}
}

