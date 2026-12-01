#include "Dashboard/TraceOverview.hpp"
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
    ImVec4 color;
};
struct RowGroup {
    const char* title;
    std::array<Lane, 3> lanes;
};
constexpr RowGroup groups[] = {
    {"CPU and scheduling", {{{Track::scheduler, "Scheduler", {.18f,.39f,.82f,1}},
                             {Track::profile, "CPU samples", {.50f,.34f,.73f,1}},
                             {Track::interrupt, "Interrupts and DPCs", {.73f,.39f,.19f,1}}}}},
    {"I/O activity", {{{Track::storage, "Physical disk", {.08f,.50f,.37f,1}},
                       {Track::files, "File I/O", {.47f,.36f,.72f,1}},
                       {Track::network, "Network", {.22f,.43f,.73f,1}}}}},
    {"Process and driver activity", {{{Track::process, "Process and image", {.20f,.44f,.67f,1}},
                                      {Track::driver, "Driver callbacks", {.53f,.31f,.70f,1}},
                                      {Track::memory, "Memory events", {.70f,.41f,.15f,1}}}}},
    {"Other events and integrity", {{{Track::other, "Other providers", {.22f,.47f,.67f,1}},
                                      {Track::integrity, "Trace loss markers", {.76f,.30f,.22f,1}},
                                      {Track::count, nullptr, {}}}}}
};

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
    ImGui::BeginChild("summary", ImVec2(0, height), ImGuiChildFlags_Borders|ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::SetWindowFontScale(1.11f);
    ImGui::TextUnformatted(group.title);
    ImGui::SetWindowFontScale(1.f);
    ImGui::Spacing();
    for (std::size_t i = 0; i < group.lanes.size(); ++i) {
        const auto& lane = group.lanes[i];
        if (!lane.text) continue;
        ImGui::ColorButton(lane.text, lane.color, ImGuiColorEditFlags_NoTooltip, ImVec2(7, 7));
        ImGui::SameLine();
        ImGui::Text("%s", lane.text);
        ImGui::SameLine();
        ImGui::TextDisabled("%llu", static_cast<unsigned long long>(counts[i]));
    }
    const auto count = counts[0] + counts[1] + counts[2];
    if (count) {
        const auto begin = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        double offset{};
        auto* draw = ImGui::GetWindowDrawList();
        const float y = begin.y + 8;
        for (std::size_t i = 0; i < group.lanes.size(); ++i) {
            const auto end = offset + static_cast<double>(counts[i]) / static_cast<double>(count);
            if (end > offset) draw->AddRectFilled({begin.x + width * static_cast<float>(offset), y},
                {begin.x + width * static_cast<float>(end), y + 6.f},
                ImGui::ColorConvertFloat4ToU32(group.lanes[i].color));
            offset = end;
        }
    }
    ImGui::EndChild();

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
                auto fill = lane.color; fill.w = .14f;
                ImPlot::SetNextFillStyle(fill);
                ImPlot::PlotShaded(lane.text, times.data(), readings[i].data(), n, 0.0);
            }
            ImPlot::SetNextLineStyle(lane.color, 1.7f);
            ImPlot::PlotLine(lane.text, times.data(), readings[i].data(), n);
        }
        ImPlot::EndPlot();
    }
}
}

void draw_trace_overview(const Snapshot& snapshot, bool recent) {
    if (snapshot.buckets.empty() || !(snapshot.bucket_width > 0.)) {
        ImGui::TextDisabled("Waiting for trace events.");
        return;
    }
    const double high = std::max(snapshot.last + snapshot.bucket_width * .5, snapshot.first + .05);
    const double low = recent ? std::max(snapshot.first - snapshot.bucket_width * .5, high - 60.) :
                                snapshot.first - snapshot.bucket_width * .5;
    ImGui::TextDisabled("Events per second · %s · %.3g s aggregation", recent ? "latest minute" : "full capture",
                        snapshot.bucket_width);
    if (snapshot.trace.events_lost || snapshot.trace.buffers_lost)
        ImGui::TextWrapped("ETW reported loss. Charts summarize the delivered events.");
    const auto height = std::clamp((ImGui::GetContentRegionAvail().y - 12.f) / std::size(groups), 130.f, 200.f);
    const bool aligned = ImPlot::BeginAlignedPlots("trace-alignment");
    if (ImGui::BeginTable("trace-overview", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings)) {
        ImGui::TableSetupColumn("Summary", ImGuiTableColumnFlags_WidthFixed, 265.f);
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

