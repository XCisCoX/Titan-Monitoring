#include "Dashboard/NetworkActivity.hpp"
#include "Dashboard/Native.hpp"
#include "Shared/Utf.hpp"
#include <imgui.h>
#include <implot.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <string_view>
#include <tuple>

namespace titan::dashboard {
namespace {
constexpr int chart_seconds = 60;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr ImVec4 receive_color{.10f,.55f,.50f,1}, send_color{.74f,.32f,.22f,1};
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
              std::optional<ProcessNetworkScope> process) {
        if (process != process_) search_.fill(0);
        if (snapshot != last_ || process != process_) {
            process_ = process;
            refresh(snapshot.get());
            last_ = std::move(snapshot);
        }
        ImGui::SetWindowFontScale(1.65f);
        ImGui::TextUnformatted("Network activity");
        ImGui::SetWindowFontScale(1.f);
        if (!last_) {
            ImGui::TextDisabled(process_ ? "Live network readings are unavailable for this process instance." :
                "Start a live Balanced capture to see application traffic.");
            return;
        }
        if (last_->status) {
            ImGui::TextWrapped("Capture failed. %s", utf8(windows_error(last_->status)).c_str());
            return;
        }
        if (last_->finished)
            ImGui::TextDisabled("Capture stopped. Showing the final observed window.");
        if (elapsed_ <= 0.) {
            ImGui::TextDisabled("Waiting for a complete ETW sampling interval.");
            return;
        }
        ImGui::TextColored(receive_color, "Received  %s", rate(total_.rx, elapsed_).c_str());
        ImGui::SameLine(0, 25);
        ImGui::TextColored(send_color, "Sent  %s", rate(total_.tx, elapsed_).c_str());
        ImGui::SameLine(0, 25);
        ImGui::TextDisabled("Observed TCP/UDP · %.1f s", elapsed_);
        if (last_->trace.events_lost || last_->trace.buffers_lost)
            ImGui::TextDisabled("ETW reported loss. Rates reflect the delivered records.");
        ImGui::SetNextItemWidth(340);
        ImGui::InputTextWithHint("##flows", "Search application, PID or endpoint", search_.data(), search_.size());

        const float table_height = std::max(120.f, ImGui::GetContentRegionAvail().y * .63f);
        if (ImGui::BeginTable("network", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_Resizable | ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp,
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
            const auto* sort = ImGui::TableGetSortSpecs();
            const auto column = sort && sort->SpecsCount ? sort->Specs[0].ColumnIndex : 5;
            const bool asc = sort && sort->SpecsCount && sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            std::vector<const Application*> rows;
            rows.reserve(apps_.size());
            for (const auto& app : apps_) rows.push_back(&app);
            std::ranges::sort(rows, [&](const Application* a, const Application* b) {
                if (column == 0 && a->name != b->name) return asc ? a->name < b->name : a->name > b->name;
                if (column == 1 && a->pid != b->pid) return asc ? a->pid < b->pid : a->pid > b->pid;
                const auto rate_for = [column](const Application* app) { return column == 5 ? app->traffic.rx : app->traffic.tx; };
                if (column >= 5 && rate_for(a) != rate_for(b)) return asc ? rate_for(a) < rate_for(b) : rate_for(a) > rate_for(b);
                return std::tie(a->pid, a->generation) < std::tie(b->pid, b->generation);
            });
            const auto term = lowercase(search_.data());
            int displayed{};
            for (const auto* row : rows) {
                const auto& app = *row;
                const auto matches_flow = [&](const Flow& flow) {
                    return lowercase(flow.source).contains(term) || lowercase(flow.destination).contains(term) ||
                        lowercase(flow.protocol).contains(term);
                };
                const auto pid = app.pid == unknown_id ? std::string("-") : std::to_string(app.pid);
                const bool match_app = term.empty() || lowercase(app.name).contains(term) ||
                    lowercase(app.path).contains(term) || pid == term;
                if (!match_app && !std::ranges::any_of(app.flows, matches_flow)) continue;
                if (displayed++ >= 256) break;
                ImGui::PushID(static_cast<int>(app.pid));
                ImGui::PushID(std::to_string(app.generation).c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const bool expanded = ImGui::TreeNodeEx("application",
                    ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_NoTreePushOnOpen,
                    "%s", app.name.c_str());
                if (!app.path.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", app.path.c_str());
                if (ImGui::BeginPopupContextItem("PacketCapture", ImGuiPopupFlags_MouseButtonRight)) {
                    if (ImGui::MenuItem("Live packets...", nullptr, false,
                        !last_->finished && app.pid != unknown_id && app.generation > 0)) {
                        inspect(app.pid, app.generation, app.name);
                    }
                    ImGui::EndPopup();
                }
                ImGui::TableNextColumn(); ImGui::TextUnformatted(pid.c_str());
                ImGui::TableNextColumn(); ImGui::TextDisabled("%zu", app.flows.size());
                ImGui::TableSetColumnIndex(5); shaded_rate(app.traffic.rx, elapsed_, receive_color);
                ImGui::TableNextColumn(); shaded_rate(app.traffic.tx, elapsed_, send_color);
                if (expanded) {
                    int details{};
                    for (const auto& flow : app.flows) {
                        if (!match_app && !matches_flow(flow)) continue;
                        if (details++ >= 64) break;
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(flow.protocol.c_str());
                        ImGui::TableNextColumn(); ImGui::TextUnformatted(flow.source.empty() ? "-" : flow.source.c_str());
                        ImGui::TableNextColumn(); ImGui::TextUnformatted(flow.destination.empty() ? "-" : flow.destination.c_str());
                        ImGui::TableNextColumn(); shaded_rate(flow.traffic.rx, elapsed_, receive_color);
                        ImGui::TableNextColumn(); shaded_rate(flow.traffic.tx, elapsed_, send_color);
                    }
                }
                ImGui::PopID();
                ImGui::PopID();
            }
            if (!displayed) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextDisabled(term.empty() ? "No traffic observed" : "No matching traffic");
            }
            ImGui::EndTable();
        }
        const float chart_height = ImGui::GetContentRegionAvail().y;
        if (chart_height < 75) return;
        if (ImPlot::BeginPlot("##observed-traffic", ImVec2(-1, chart_height), ImPlotFlags_NoMenus)) {
            ImPlot::SetupAxes(nullptr, "KiB/s", ImPlotAxisFlags_Lock, ImPlotAxisFlags_Lock);
            ImPlot::SetupAxesLimits(-60., 0., 0., std::max(1., peak_ * 1.12), ImPlotCond_Always);
            ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f s");
            auto receive = receive_color; receive.w = .15f;
            ImPlot::SetNextFillStyle(receive);
            ImPlot::PlotShaded("Received", times_.data(), rx_.data(), chart_seconds, 0.);
            ImPlot::SetNextLineStyle(receive_color, 2.f);
            ImPlot::PlotLine("Received", times_.data(), rx_.data(), chart_seconds);
            ImPlot::SetNextLineStyle(send_color, 2.f);
            ImPlot::PlotLine("Sent", times_.data(), tx_.data(), chart_seconds);
            ImPlot::EndPlot();
        }
    }

private:
    void refresh(const Snapshot* snapshot) {
        apps_.clear();
        total_ = {};
        elapsed_ = peak_ = 0;
        if (!snapshot || snapshot->total == 0) return;
        const double end = std::floor(snapshot->last);
        const double retained = snapshot->network_retained_from;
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
            auto& group = groups[{point.pid,point.generation,point.app}];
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
    }

    std::shared_ptr<const Snapshot> last_;
    std::optional<ProcessNetworkScope> process_;
    std::vector<Application> apps_;
    Traffic total_;
    std::array<double, chart_seconds> times_{}, rx_{}, tx_{};
    std::array<char, 128> search_{};
    double elapsed_{}, peak_{};
};

NetworkActivity::NetworkActivity() : impl_(std::make_unique<Impl>()) {}
NetworkActivity::~NetworkActivity() = default;
void NetworkActivity::draw(std::shared_ptr<const Snapshot> snapshot, const Inspect& inspect,
                           std::optional<ProcessNetworkScope> process) {
    impl_->draw(std::move(snapshot), inspect, process);
}
}

