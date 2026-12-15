#include "Dashboard/NetworkActivity.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/Theme.hpp"
#include "Shared/Utf.hpp"
#include <imgui.h>
#include <implot.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <tuple>

namespace titan::dashboard {
namespace {
constexpr int chart_seconds = 60;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
ImVec4 receive_color() { return ui::colors().series[2]; }
ImVec4 send_color() { return ui::colors().series[0]; }
constexpr double kib = 1024.;

struct Traffic {
    double rx{}, tx{};
    void add(const NetworkPoint& point) { (point.incoming ? rx : tx) += static_cast<double>(point.bytes); }
    double bytes() const { return rx + tx; }
};

struct Flow {
    std::string protocol, source, destination;
    Traffic traffic;
};

struct Application {
    std::uint32_t pid;
    std::int64_t generation;
    std::string name, path;
    Traffic traffic;
    std::vector<Flow> flows;
};

std::string rate(double bytes, double interval) {
    char text[48]{};
    const auto speed = bytes / interval;
    if (speed >= 1024. * kib) std::snprintf(text, sizeof(text), "%.2f MiB/s", speed / (kib*kib));
    else std::snprintf(text, sizeof(text), "%.2f KiB/s", speed / kib);
    return text;
}

std::string lowercase(std::string text) {
    for (auto& ch : text) if ('A' <= ch && ch <= 'Z') ch += 'a' - 'A';
    return text;
}

std::tuple<std::string,std::string,std::string> endpoint_names(std::string_view text) {
    const auto protocol = text.find(' ');
    const auto separator = text.find(" -> ");
    if (protocol == std::string_view::npos || separator == std::string_view::npos || separator <= protocol)
        return {std::string(text), "", ""};
    return {std::string(text.substr(0,protocol)), std::string(text.substr(protocol+1,separator-protocol-1)),
            std::string(text.substr(separator+4))};
}

void shaded_rate(double bytes, double interval, const ImVec4& color) {
    if (bytes > 0) {
        auto tint = color;
        tint.w = static_cast<float>(std::clamp(bytes / (interval * 30. * kib), .15, 1.) * .19);
        ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, ImGui::ColorConvertFloat4ToU32(tint));
    }
    ImGui::TextUnformatted(rate(bytes, interval).c_str());
}
}

class NetworkActivity::Impl {
public:
    void draw(std::shared_ptr<const Snapshot> snapshot, const Inspect& inspect,
              std::optional<ProcessNetworkScope> process, bool show_heading,
              std::optional<AdapterRate> adapter, const NameResolver& resolve_name) {
        adapter_ = adapter;
        resolve_name_ = resolve_name;
        if (process != process_) search_.fill(0);
        if (snapshot != last_ || process != process_) {
            process_ = process;
            refresh(snapshot.get());
            last_ = std::move(snapshot);
        }
        if (show_heading)
            ui::section_heading("Network", "Observed TCP/UDP transfers · expand an application to inspect its endpoints");
        if (!last_) {
            ui::empty_state("Network source unavailable", process_ ?
                "Live readings are unavailable for this process instance. Connect to the collector to inspect supported traffic." :
                "Start a live Balanced capture to see application traffic. No traffic is shown until a source is available.", !process_);
            return;
        }
        if (last_->status) {
            ui::badge("Collector error", ui::Tone::critical);
            ImGui::TextWrapped("%s", utf8(windows_error(last_->status)).c_str());
            ImGui::TextDisabled("Reconnect the collector after resolving the reported Windows error.");
            return;
        }
        ui::badge(last_->finished ? "Historical window" : "Live event source", last_->finished ? ui::Tone::neutral : ui::Tone::success, !last_->finished);
        if (elapsed_ <= 0.) {
            ui::empty_state("Collecting first interval", "Waiting for a complete ETW sampling interval. Unknown activity is not displayed as zero.");
            return;
        }
        ImGui::TextColored(receive_color(), "Received  %s", rate(total_.rx, elapsed_).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(
            "Delivered receive events over the last %.1f s.\nTransport events include loopback and tunnelled traffic; "
            "physical adapter counters do not.", elapsed_);
        ImGui::SameLine(0, 25);
        ImGui::TextColored(send_color(), "Sent  %s", rate(total_.tx, elapsed_).c_str());
        ImGui::SameLine(0, 25);
        ImGui::TextDisabled("Observed TCP/UDP · %.1f s", elapsed_);
        // Adapter counters measure physical interfaces only. Showing both
        // totals in the same place explains why a process can legitimately
        // report more traffic than the adapter peak.
        if (adapter_) {
            const auto to_mib = [](double mbps) { return mbps * 1e6 / 8. / (1024. * 1024.); };
            const double adapter_rx = to_mib(adapter_->receive_mbps);
            const double adapter_tx = to_mib(adapter_->send_mbps);
            ImGui::TextDisabled("Physical adapters  %.2f / %.2f Mbps  ≈  %.2f / %.2f MiB/s",
                adapter_->receive_mbps, adapter_->send_mbps, adapter_rx, adapter_tx);
            const auto observe = [&](double bytes) { return bytes / (elapsed_ * 1024. * 1024.); };
            const double transport_rx = observe(total_.rx);
            const double transport_tx = observe(total_.tx);
            if (transport_rx > adapter_rx * 1.15 || transport_tx > adapter_tx * 1.15) {
                ui::badge("Higher than adapters", ui::Tone::info);
                ImGui::SameLine();
                ImGui::TextDisabled("Loopback or tunnelled transfers are visible to transport events only.");
            }
            if (loopback_rx_ + loopback_tx_ > 0.) {
                ImGui::TextDisabled("Loopback share  %s / %s observed", rate(loopback_rx_, elapsed_).c_str(),
                    rate(loopback_tx_, elapsed_).c_str());
            }
        }
        if (last_->trace.events_lost || last_->trace.buffers_lost || last_->trace.live_delivery_lost)
            ImGui::TextDisabled("ETW reported loss. Rates reflect the delivered records.");
        ImGui::TextDisabled("Per-process rates use the same transport window, not a share of adapter octets.");
        ImGui::SetNextItemWidth(std::min(400.f * ui::scale(), ImGui::GetContentRegionAvail().x));
        ImGui::InputTextWithHint("##flows", "Search application, PID or endpoint", search_.data(), search_.size());

        const float table_height = std::max(120.f, ImGui::GetContentRegionAvail().y * .63f);
        if (ImGui::BeginTable("network", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_Resizable | ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Hideable | ImGuiTableFlags_Reorderable,
                            ImVec2(-1, table_height))) {
            ImGui::TableSetupColumn("Application", 0, 2.2f);
            ImGui::TableSetupColumn("PID", 0, .7f);
            ImGui::TableSetupColumn("Protocol", ImGuiTableColumnFlags_NoSort, .7f);
            ImGui::TableSetupColumn("Local endpoint", ImGuiTableColumnFlags_NoSort, 1.65f);
            ImGui::TableSetupColumn("Remote endpoint", ImGuiTableColumnFlags_NoSort, 1.65f);
            ImGui::TableSetupColumn("Receive", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, 1.f);
            ImGui::TableSetupColumn("Send", ImGuiTableColumnFlags_PreferSortDescending, 1.f);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            auto* sort = ImGui::TableGetSortSpecs();
            const auto column = sort && sort->SpecsCount ? sort->Specs[0].ColumnIndex : 5;
            const bool asc = sort && sort->SpecsCount && sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            const auto term = lowercase(search_.data());
            if (rows_dirty_ || term != cached_term_ || column != cached_column_ || asc != cached_ascending_ ||
                (sort && sort->SpecsDirty)) {
                rebuild_rows(term, column, asc);
                if (sort) sort->SpecsDirty = false;
            }
            ImGuiListClipper clipper;
            const auto row_height = ImGui::GetTextLineHeight() + 2 * ImGui::GetStyle().CellPadding.y;
            clipper.Begin(static_cast<int>(visible_rows_.size()), row_height);
            while (clipper.Step()) for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                const auto& row = visible_rows_[index];
                const auto& app = apps_[row.app];
                ImGui::PushID(static_cast<int>(app.pid));
                ImGui::PushID(std::to_string(app.generation).c_str());
                ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
                if (row.flow) {
                    const auto& flow = app.flows[*row.flow];
                    ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(flow.protocol.c_str());
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(flow.source.empty() ? "Unavailable" : flow.source.c_str());
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(flow.destination.empty() ? "Unavailable" : flow.destination.c_str());
                    ImGui::TableNextColumn(); shaded_rate(flow.traffic.rx, elapsed_, receive_color());
                    ImGui::TableNextColumn(); shaded_rate(flow.traffic.tx, elapsed_, send_color());
                } else {
                    ImGui::TableSetColumnIndex(0);
                    const auto key = std::pair{app.pid, app.generation};
                    const bool open = expanded_.contains(key);
                    ImGui::SetNextItemOpen(open, ImGuiCond_Always);
                    const bool expanded = ImGui::TreeNodeEx("application",
                        ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_NoTreePushOnOpen,
                        "%s", app.name.c_str());
                    if (ImGui::IsItemToggledOpen()) {
                        if (expanded) expanded_.insert(key); else expanded_.erase(key);
                        rows_dirty_ = true;
                    }
                    if (!app.path.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", app.path.c_str());
                    if (ImGui::BeginPopupContextItem("PacketCapture", ImGuiPopupFlags_MouseButtonRight)) {
                        if (ImGui::MenuItem("Copy application")) ImGui::SetClipboardText(app.name.c_str());
                        if (ImGui::MenuItem("Copy executable path", nullptr, false, !app.path.empty()))
                            ImGui::SetClipboardText(app.path.c_str());
                        if (ImGui::MenuItem("Live packets...", nullptr, false,
                            bool(inspect) && !last_->finished && app.pid != unknown_id && app.generation > 0))
                            inspect(app.pid, app.generation, app.name);
                        ImGui::EndPopup();
                    }
                    ImGui::TableNextColumn();
                    if (app.pid == unknown_id) ImGui::TextDisabled("Unavailable"); else ImGui::Text("%u", app.pid);
                    ImGui::TableNextColumn(); ImGui::TextDisabled("%zu flows", app.flows.size());
                    ImGui::TableSetColumnIndex(5); shaded_rate(app.traffic.rx, elapsed_, receive_color());
                    ImGui::TableNextColumn(); shaded_rate(app.traffic.tx, elapsed_, send_color());
                }
                ImGui::PopID();
                ImGui::PopID();
            }
            if (visible_rows_.empty()) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextDisabled(term.empty() ? "No TCP/UDP transfers in this interval" : "No matching application or endpoint");
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Retained TCP/UDP history · gaps indicate unavailable coverage");
        const float chart_height = ImGui::GetContentRegionAvail().y;
        if (chart_height < 75) return;
        if (ImPlot::BeginPlot("##observed-traffic", ImVec2(-1, chart_height), ImPlotFlags_NoMenus)) {
            ImPlot::SetupAxes(nullptr, "KiB/s", ImPlotAxisFlags_Lock, ImPlotAxisFlags_Lock);
            ImPlot::SetupAxesLimits(-60., 0., 0., std::max(1., peak_ * 1.12), ImPlotCond_Always);
            ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f s");
            auto receive = receive_color(); receive.w = .15f;
            ImPlot::SetNextFillStyle(receive);
            ImPlot::PlotShaded("Received", times_.data(), rx_.data(), chart_seconds, 0.);
            ImPlot::SetNextLineStyle(receive_color(), 2.f);
            ImPlot::PlotLine("Received", times_.data(), rx_.data(), chart_seconds);
            ImPlot::SetNextLineStyle(send_color(), 2.f);
            ImPlot::PlotLine("Sent", times_.data(), tx_.data(), chart_seconds);
            ImPlot::EndPlot();
        }
    }

private:
    struct VisibleRow { std::size_t app; std::optional<std::size_t> flow; };

    void rebuild_rows(const std::string& term, int column, bool ascending) {
        std::vector<std::size_t> order;
        order.reserve(apps_.size());
        for (std::size_t index = 0; index < apps_.size(); ++index) order.push_back(index);
        std::ranges::sort(order, [&](auto first, auto second) {
            const auto& a = apps_[first]; const auto& b = apps_[second];
            if (column == 0 && a.name != b.name) return ascending ? a.name < b.name : a.name > b.name;
            if (column == 1 && a.pid != b.pid) return ascending ? a.pid < b.pid : a.pid > b.pid;
            const auto value = [column](const Application& app) { return column == 5 ? app.traffic.rx : app.traffic.tx; };
            if (column >= 5 && value(a) != value(b)) return ascending ? value(a) < value(b) : value(a) > value(b);
            return std::tie(a.pid, a.generation, a.name) < std::tie(b.pid, b.generation, b.name);
        });
        visible_rows_.clear();
        for (const auto index : order) {
            const auto& app = apps_[index];
            const bool matches = term.empty() || lowercase(app.name).contains(term) || lowercase(app.path).contains(term) ||
                std::to_string(app.pid).contains(term);
            const auto matches_flow = [&](const Flow& flow) {
                return lowercase(flow.protocol).contains(term) || lowercase(flow.source).contains(term) ||
                    lowercase(flow.destination).contains(term);
            };
            if (!matches && !std::ranges::any_of(app.flows, matches_flow)) continue;
            if (!matches) expanded_.insert({app.pid, app.generation});
            visible_rows_.push_back({index, {}});
            if (!matches || expanded_.contains({app.pid, app.generation})) {
                for (std::size_t flow = 0; flow < app.flows.size(); ++flow)
                    if (matches || matches_flow(app.flows[flow])) visible_rows_.push_back({index, flow});
            }
        }
        cached_term_ = term;
        cached_column_ = column;
        cached_ascending_ = ascending;
        rows_dirty_ = false;
    }

    void refresh(const Snapshot* snapshot) {
        apps_.clear();
        rows_dirty_ = true;
        total_ = {};
        elapsed_ = peak_ = 0;
        loopback_rx_ = loopback_tx_ = 0.;
        if (!snapshot || snapshot->total == 0) return;
        const double end = std::floor(snapshot->last);
        const double retained = std::max(snapshot->first, snapshot->network_retained_from);
        const double from = std::max(retained, end - 5.);
        if (end - from < .25) return;
        elapsed_ = end - from;

        using AppKey = std::tuple<std::uint32_t,std::int64_t,std::string>;
        using Endpoint = std::tuple<std::string,std::string,std::string>;
        struct Group { Traffic total; std::map<Endpoint,Traffic> flows; };
        std::map<AppKey,Group> groups;
        std::array<Traffic, chart_seconds> trend{};
        for (const auto& point : snapshot->network) {
            if (process_ && (snapshot->trace.clock_type != 1 || point.pid != process_->identity.pid ||
                             point.raw < process_->first_observed)) continue;
            if (point.seconds >= std::max(retained,end-chart_seconds) && point.seconds < end) {
                const auto index = static_cast<int>(std::floor(point.seconds) - (end - chart_seconds));
                if (index >= 0 && index < chart_seconds) trend[index].add(point);
            }
            if (point.seconds < from || point.seconds >= end) continue;
            total_.add(point);
            if (point.loopback) (point.incoming ? loopback_rx_ : loopback_tx_) += static_cast<double>(point.bytes);
            auto app_name = point.app;
            if (app_name.empty() && resolve_name_) app_name = resolve_name_(point.pid);
            auto& group = groups[{point.pid,point.generation,app_name}];
            group.total.add(point);
            auto endpoint = endpoint_names(point.endpoints);
            if (point.incoming) std::swap(std::get<1>(endpoint), std::get<2>(endpoint));
            group.flows[std::move(endpoint)].add(point);
        }
        for (int i = 0; i < chart_seconds; ++i) {
            times_[i] = i - chart_seconds + .5;
            const double bucket_end = end + i - chart_seconds + 1.;
            const auto duration = bucket_end - std::max(bucket_end - 1., retained);
            rx_[i] = duration >= .25 ? trend[i].rx / (duration * kib) : missing;
            tx_[i] = duration >= .25 ? trend[i].tx / (duration * kib) : missing;
            if (duration >= .25) peak_ = std::max({peak_, rx_[i], tx_[i]});
        }
        for (auto& [app, group] : groups) {
            auto& [pid, generation, name] = app;
            const auto separator = name.find_last_of("/\\");
            auto& result = apps_.emplace_back(Application{pid, generation,
                name.empty() ? "Application unavailable" : name.substr(separator == std::string::npos ? 0 : separator + 1),
                separator == std::string::npos ? std::string{} : name, group.total, {}});
            for (auto& [endpoint, traffic] : group.flows) {
                const auto& [protocol, source, destination] = endpoint;
                result.flows.push_back({protocol,source,destination,traffic});
            }
            std::ranges::sort(result.flows, [](const Flow& a, const Flow& b) {
                return a.traffic.bytes() > b.traffic.bytes();
            });
        }
        std::erase_if(expanded_, [&](const auto& key) {
            return std::ranges::none_of(apps_, [&](const auto& app) {
                return key.first == app.pid && key.second == app.generation;
            });
        });
    }

    std::shared_ptr<const Snapshot> last_;
    std::optional<ProcessNetworkScope> process_;
    std::vector<Application> apps_;
    std::vector<VisibleRow> visible_rows_;
    std::set<std::pair<std::uint32_t, std::int64_t>> expanded_;
    std::string cached_term_;
    int cached_column_{-1};
    bool cached_ascending_{}, rows_dirty_{true};
    Traffic total_;
    std::array<double, chart_seconds> times_{}, rx_{}, tx_{};
    std::array<char, 128> search_{};
    double elapsed_{}, peak_{};
    double loopback_rx_{}, loopback_tx_{};
    std::optional<AdapterRate> adapter_;
    NameResolver resolve_name_;
};

NetworkActivity::NetworkActivity() : impl_(std::make_unique<Impl>()) {}
NetworkActivity::~NetworkActivity() = default;
void NetworkActivity::draw(std::shared_ptr<const Snapshot> snapshot, const Inspect& inspect,
                           std::optional<ProcessNetworkScope> process, bool show_heading,
                           std::optional<AdapterRate> adapter, const NameResolver& resolve_name) {
    impl_->draw(std::move(snapshot), inspect, process, show_heading, adapter, resolve_name);
}
}

