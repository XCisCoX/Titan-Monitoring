#include "Dashboard/Performance.hpp"
#include "Dashboard/ProcessActions.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/Session.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <pdh.h>
#include <psapi.h>
#include <tlhelp32.h>

#include "Shared/Utf.hpp"
#include <imgui.h>
#include <implot.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace titan::dashboard {
namespace {
using Clock = std::chrono::steady_clock;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double mib = 1024.0 * 1024.0, gib = 1024.0 * mib;
constexpr unsigned history_limit = 61;
constexpr std::size_t watch_limit = 12;

struct Metric {
    double primary{missing}, secondary{missing};
};
struct App {
    std::string name;
    DWORD pid{}, threads{};
    double cpu{missing}, memory{missing}, io{missing};
    std::uint64_t creation{};
    ProcessIdentity identity() const { return {pid, creation}; }
};
struct ProcessPoint {
    double seconds, cpu, memory, io{missing}, disk{missing}, rx{missing}, tx{missing};
};
struct WatchRequest {
    ProcessIdentity identity;
    std::int64_t start{};
};
struct ProcessHistory {
    ProcessIdentity identity;
    std::deque<ProcessPoint> points;
    bool visible{};
};
struct Sample {
    double seconds{};
    std::array<Metric, 4> metrics;
    double ram_total{missing};
};
struct PerformanceSnapshot {
    std::deque<Sample> samples;
    std::vector<App> apps;
    std::vector<ProcessHistory> watched;
    unsigned cores{};
    bool process_snapshot{};
};
struct Timing {
    std::uint64_t creation, time;
    std::uint64_t read{}, write{};
    bool io_known{};
};
struct Network {
    std::uint64_t incoming, outgoing;
};

double read_counter(PDH_HCOUNTER counter) {
    PDH_FMT_COUNTERVALUE value{};
    if (!counter || PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, nullptr, &value) != ERROR_SUCCESS ||
        value.CStatus > 1 || !std::isfinite(value.doubleValue) || value.doubleValue < 0) return missing;
    return value.doubleValue;
}

class SystemCounters {
public:
    SystemCounters() {
        if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) return;
        PdhAddEnglishCounterW(query_, L"\\Processor Information(_Total)\\% Processor Time", 0, &cpu_);
        PdhAddEnglishCounterW(query_, L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec", 0, &read_);
        PdhAddEnglishCounterW(query_, L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec", 0, &write_);
    }

    ~SystemCounters() { if (query_) PdhCloseQuery(query_); }

    Sample sample(double seconds, double interval) {
        Sample sample;
        sample.seconds = seconds;
        if (query_ && PdhCollectQueryData(query_) == ERROR_SUCCESS) {
            sample.metrics[0].primary = read_counter(cpu_);
            sample.metrics[2] = {read_counter(read_) / mib, read_counter(write_) / mib};
        }
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        if (GlobalMemoryStatusEx(&memory) && memory.ullAvailPhys <= memory.ullTotalPhys) {
            sample.ram_total = memory.ullTotalPhys / gib;
            sample.metrics[1].primary = (memory.ullTotalPhys - memory.ullAvailPhys) / gib;
        }
        sample.metrics[3] = network(interval);
        return sample;
    }

private:
    Metric network(double interval) {
        PMIB_IF_TABLE2 table{};
        if (GetIfTable2(&table) != NO_ERROR) {
            network_.clear();
            return {};
        }
        struct Release {
            PMIB_IF_TABLE2 value;
            ~Release() { FreeMibTable(value); }
        } release{table};
        std::unordered_map<std::uint64_t, Network> next;
        double incoming = 0, outgoing = 0;
        std::size_t matched = 0;
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const auto& row = table->Table[i];
            if (row.OperStatus != IfOperStatusUp || row.Type == IF_TYPE_SOFTWARE_LOOPBACK ||
                row.Type == IF_TYPE_TUNNEL || !row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
            const auto id = row.InterfaceLuid.Value;
            next.emplace(id, Network{row.InOctets, row.OutOctets});
            const auto old = network_.find(id);
            if (old == network_.end() || row.InOctets < old->second.incoming ||
                row.OutOctets < old->second.outgoing) continue;
            incoming += static_cast<double>(row.InOctets - old->second.incoming);
            outgoing += static_cast<double>(row.OutOctets - old->second.outgoing);
            ++matched;
        }
        const bool same_interfaces = next.size() == network_.size() &&
            std::ranges::all_of(next, [&](const auto& entry) { return network_.contains(entry.first); });
        network_ = std::move(next);
        if (!matched || matched != network_.size() || !same_interfaces || interval <= 0) return {};
        return {incoming * 8 / (interval * 1'000'000.), outgoing * 8 / (interval * 1'000'000.)};
    }

    PDH_HQUERY query_{};
    PDH_HCOUNTER cpu_{}, read_{}, write_{};
    std::unordered_map<std::uint64_t, Network> network_;
};

bool process_activity(PerformanceSnapshot& snapshot, std::unordered_map<DWORD, Timing>& prior, double interval) {
    HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (list == INVALID_HANDLE_VALUE) { prior.clear(); return false; }
    struct Release {
        HANDLE handle;
        ~Release() { CloseHandle(handle); }
    } release{list};
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(list, &entry)) { prior.clear(); return false; }
    std::unordered_map<DWORD, Timing> next;
    do {
        if (entry.th32ProcessID == 0) continue;
        App app{utf8(entry.szExeFile), entry.th32ProcessID, entry.cntThreads};
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, app.pid);
        if (process) {
            Release process_handle{process};
            FILETIME creation{}, exit{}, kernel{}, user{};
            if (GetProcessTimes(process, &creation, &exit, &kernel, &user)) {
                Timing current{filetime_ticks(creation), filetime_ticks(kernel) + filetime_ticks(user)};
                IO_COUNTERS io{};
                if (GetProcessIoCounters(process, &io)) {
                    current.read = io.ReadTransferCount;
                    current.write = io.WriteTransferCount;
                    current.io_known = true;
                }
                app.creation = current.creation;
                next.emplace(app.pid, current);
                const auto old = prior.find(app.pid);
                if (old != prior.end() && old->second.creation == current.creation &&
                    old->second.time <= current.time && interval > 0 && snapshot.cores) {
                    const double capacity = interval * 10'000'000. * snapshot.cores;
                    app.cpu = std::clamp(100. * static_cast<double>(current.time - old->second.time) / capacity, 0., 100.);
                    if (current.io_known && old->second.io_known && current.read >= old->second.read &&
                        current.write >= old->second.write) {
                        app.io = (static_cast<double>(current.read - old->second.read) +
                                  static_cast<double>(current.write - old->second.write)) / (interval * mib);
                    }
                }
            }
            PROCESS_MEMORY_COUNTERS memory{};
            if (GetProcessMemoryInfo(process, &memory, sizeof(memory)))
                app.memory = memory.WorkingSetSize / mib;
        }
        snapshot.apps.push_back(std::move(app));
    } while (Process32NextW(list, &entry));
    const bool complete = GetLastError() == ERROR_NO_MORE_FILES;
    prior = std::move(next);
    return complete;
}

constexpr const char* labels[] = {"Processor", "Memory", "Disk", "Network"};
constexpr const char* subtitles[] = {"Total CPU utilization", "Physical memory in use", "Physical disk throughput", "Active network adapters"};
constexpr const char* units[] = {"%", "GiB", "MiB/s", "Mbps"};
constexpr const char* primary_labels[] = {"Total CPU", "Total memory in use", "Read", "Receive"};
constexpr const char* secondary_labels[] = {"", "", "Write", "Send"};
constexpr ImVec4 colors[] = {{.13f,.37f,.85f,1}, {.47f,.27f,.76f,1}, {.05f,.52f,.37f,1}, {.72f,.32f,.15f,1}};
constexpr ImVec4 second_color{.49f,.31f,.68f,1};
constexpr ImVec4 process_colors[watch_limit] = {
    {.77f,.25f,.18f,1}, {.04f,.51f,.35f,1}, {.55f,.34f,.65f,1}, {.73f,.45f,.04f,1},
    {.04f,.50f,.62f,1}, {.72f,.24f,.52f,1}, {.31f,.53f,.12f,1}, {.45f,.37f,.29f,1},
    {.38f,.37f,.75f,1}, {.65f,.43f,.27f,1}, {.10f,.49f,.49f,1}, {.54f,.34f,.16f,1}
};

std::string value(double x, const char* unit) {
    if (!std::isfinite(x)) return "Unavailable";
    char buffer[48]{};
    if (std::string_view(unit) == "MiB/s" && x < 1.) {
        snprintf(buffer, sizeof(buffer), "%.1f KiB/s", x * 1024.);
    } else snprintf(buffer, sizeof(buffer), "%.1f%s%s", x, unit[0] == '%' ? "" : " ", unit);
    return buffer;
}

void heading(const char* label, float size) {
    ImGui::SetWindowFontScale(size);
    ImGui::TextUnformatted(label);
    ImGui::SetWindowFontScale(1.f);
}
}

class Performance::Impl {
public:
    Impl() : worker_([this](std::stop_token stop) { run(stop); }) {}

    bool ready() const {
        const auto snapshot = snapshot_.load();
        return snapshot && snapshot->samples.size() > 1 && snapshot->process_snapshot &&
            !snapshot->apps.empty() && std::isfinite(snapshot->samples.back().metrics[0].primary) &&
            std::isfinite(snapshot->samples.back().metrics[1].primary);
    }

    void find_process(std::uint32_t pid) {
        focused_pid_ = pid;
        std::snprintf(search_.data(), search_.size(), "%lu", static_cast<unsigned long>(pid));
    }

    void show_disk() { selected_ = 2; }

    void set_network_source(std::shared_ptr<const Snapshot> source) {
        if (source != ui_network_) {
            ui_network_ = source;
            network_source_.store(std::move(source));
        }
    }

    void request_watch(std::uint32_t pid) {
        if (startup_watches_.size() < watch_limit &&
            std::ranges::find(startup_watches_, pid) == startup_watches_.end())
            startup_watches_.push_back(pid);
    }

    std::size_t ready_watches() const {
        const auto snapshot = snapshot_.load();
        return snapshot ? static_cast<std::size_t>(std::ranges::count_if(snapshot->watched, [](const auto& track) {
            return std::ranges::any_of(track.points, [](const auto& point) {
                return std::isfinite(point.cpu) && std::isfinite(point.memory);
            });
        })) : 0;
    }

    bool watched_transfers_ready() const {
        const auto snapshot = snapshot_.load();
        return snapshot && std::ranges::any_of(snapshot->watched, [](const auto& track) {
            const bool io = std::ranges::any_of(track.points, [](const auto& point) { return point.io > 0.; });
            const bool network = std::ranges::any_of(track.points, [](const auto& point) {
                return point.rx > 0. || point.tx > 0.;
            });
            return io && network;
        });
    }

    void overview(std::span<const DiskRate> disk_rates, bool disk_loss, bool disk_capture) {
        const auto snapshot = snapshot_.load();
        if (snapshot && snapshot->process_snapshot && !startup_watches_.empty()) {
            for (const auto pid : startup_watches_) {
                const auto app = std::ranges::find(snapshot->apps, pid, &App::pid);
                if (app != snapshot->apps.end()) toggle_watch(*app, true);
            }
            startup_watches_.clear();
        }
        const auto* latest = snapshot && !snapshot->samples.empty() ? &snapshot->samples.back() : nullptr;
        const bool counter_disk = latest && std::isfinite(latest->metrics[2].primary) &&
            std::isfinite(latest->metrics[2].secondary);
        const bool trace_disk = !counter_disk && !disk_rates.empty();
        const auto disk_reading = trace_disk ? Metric{disk_rates.back().read_bytes_per_second / mib,
            disk_rates.back().write_bytes_per_second / mib} : Metric{};
        heading("System performance", 1.65f);
        ImGui::TextDisabled("Live readings from Windows, updated once per second");
        ImGui::Spacing();
        if (ImGui::BeginTable("PerfSummary", 4, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextRow();
            for (int i = 0; i < 4; ++i) {
                ImGui::TableSetColumnIndex(i);
                ImGui::PushID(i);
                const bool selected = i == selected_;
                const auto& style = ImGui::GetStyle();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, selected ? style.Colors[ImGuiCol_FrameBgHovered]
                                                               : style.Colors[ImGuiCol_FrameBg]);
                ImGui::BeginChild("metric", ImVec2(0, ImGui::GetTextLineHeightWithSpacing()*5.1f),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                if (ImGui::Selectable(labels[i], selected)) selected_ = i;
                const auto reading = i == 2 && trace_disk ? disk_reading : latest ? latest->metrics[i] : Metric{};
                heading(value(reading.primary, units[i]).c_str(), 1.42f);
                if (i >= 2 && std::isfinite(reading.secondary)) {
                    ImGui::TextDisabled("%s %s", secondary_labels[i], value(reading.secondary, units[i]).c_str());
                } else if (i == 1 && latest && std::isfinite(latest->ram_total)) {
                    ImGui::TextDisabled("of %s", value(latest->ram_total, units[i]).c_str());
                } else if (i == 0 && snapshot && snapshot->cores) {
                    ImGui::TextDisabled("%u logical processors", snapshot->cores);
                }
                ImGui::EndChild();
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Spacing();
        if (ImGui::Button("Watched process I/O")) selected_ = 4;
        ImGui::SameLine();
        if (ImGui::Button("Watched process network")) selected_ = 5;
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        if (selected_ >= 4) {
            if (snapshot) draw_watched_transfer(*snapshot);
            return;
        }
        heading(subtitles[selected_], 1.28f);
        ImGui::TextDisabled("Last 60 seconds");
        if (!latest) return;
        const bool compare = selected_ < 2 && !watched_.empty();
        if (compare) {
            ImGui::SameLine();
            ImGui::Checkbox("Show system total", &show_total_);
            ImGui::SameLine();
            if (ImGui::BeginCombo("##tracks", (std::to_string(watched_.size()) + " tracked processes").c_str())) {
                std::optional<ProcessIdentity> remove;
                for (const auto& app : watched_) {
                    ImGui::PushID(static_cast<int>(app.identity.pid));
                    ImGui::PushID(app.label.c_str());
                    ImGui::TextColored(process_colors[app.color], "%s", app.label.c_str());
                    const auto track = std::ranges::find(snapshot->watched, app.identity, &ProcessHistory::identity);
                    if (track != snapshot->watched.end() && !track->points.empty()) {
                        const auto& point = track->points.back();
                        ImGui::SameLine();
                        if (track->visible)
                            ImGui::TextDisabled("%s CPU   %s", value(point.cpu,"%").c_str(), value(point.memory,"MiB").c_str());
                        else ImGui::TextDisabled("Exited or unavailable");
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Remove")) remove = app.identity;
                    ImGui::PopID();
                    ImGui::PopID();
                }
                if (ImGui::Selectable("Clear all")) {
                    watched_.clear();
                    publish_watches();
                } else if (remove) {
                    std::erase_if(watched_, [&](const auto& app) { return app.identity == *remove; });
                    publish_watches();
                }
                ImGui::EndCombo();
            }
        }
        if (selected_ == 2 && !counter_disk && !trace_disk) {
            ImGui::TextWrapped("%s", disk_capture
                ? "Windows physical-disk counters are unavailable. Waiting for the first complete disk trace interval."
                : "Windows physical-disk counters are unavailable. Start a Balanced or Deep capture in Trace to see disk transfers.");
            return;
        }
        if (selected_ == 2 && trace_disk) {
            ImGui::TextDisabled("%s", disk_loss ? "Source: ETW physical disk transfers · ETW reported loss"
                                               : "Source: ETW physical disk transfers");
        } else if (!std::isfinite(latest->metrics[selected_].primary))
            ImGui::TextDisabled("Waiting for a reading, or this counter is unavailable.");
        std::array<double, history_limit> times{}, first{}, second{};
        int count{};
        double ymax = 1.;
        for (const auto& sample : snapshot->samples) {
            const auto& entry = sample.metrics[selected_];
            times[count] = sample.seconds - latest->seconds;
            first[count] = entry.primary;
            second[count++] = entry.secondary;
            if (std::isfinite(entry.primary)) ymax = std::max(ymax, entry.primary);
            if (std::isfinite(entry.secondary)) ymax = std::max(ymax, entry.secondary);
        }
        if (selected_ == 2 && trace_disk) {
            count = 0;
            ymax = 0.;
            for (const auto& sample : disk_rates) {
                times[count] = sample.midpoint - disk_rates.back().midpoint - .5;
                first[count] = sample.read_bytes_per_second / mib;
                second[count] = sample.write_bytes_per_second / mib;
                ymax = std::max({ymax, first[count], second[count]});
                ++count;
            }
        }
        const bool render_total = !compare || show_total_;
        ymax = selected_ == 0 ? 100. : selected_ == 1 && std::isfinite(latest->ram_total)
            ? latest->ram_total : std::max(1., ymax * 1.15);
        if (!render_total) {
            ymax = selected_ == 0 ? 1. : .05;
            for (const auto& series : snapshot->watched) {
                for (const auto& point : series.points) {
                    const double reading = process_reading(point);
                    if (std::isfinite(reading) && point.seconds >= latest->seconds - 60.)
                        ymax = std::max(ymax, reading * 1.2);
                }
            }
        }
        const char* chart_unit = selected_ == 1 && !render_total ? "MiB" : units[selected_];
        ImGui::PushID(selected_);
        if (ImPlot::BeginPlot("##system-history", ImVec2(-1, ImGui::GetContentRegionAvail().y),
                             ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect)) {
            ImPlot::SetupAxes(nullptr, chart_unit, ImPlotAxisFlags_Lock | ImPlotAxisFlags_NoHighlight,
                             ImPlotAxisFlags_Lock | ImPlotAxisFlags_NoHighlight);
            ImPlot::SetupAxesLimits(-60., 0., 0., ymax, ImPlotCond_Always);
            ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f s");
            ImPlot::SetupLegend(compare ? ImPlotLocation_East : ImPlotLocation_NorthWest,
                compare ? ImPlotLegendFlags_Outside : ImPlotLegendFlags_Horizontal);
            if (render_total) {
                auto fill = colors[selected_]; fill.w = .14f;
                ImPlot::SetNextFillStyle(fill);
                ImPlot::PlotShaded(primary_labels[selected_], times.data(), first.data(), count, 0.);
                ImPlot::SetNextLineStyle(colors[selected_], 2.5f);
                ImPlot::PlotLine(primary_labels[selected_], times.data(), first.data(), count);
            }
            if (selected_ >= 2) {
                ImPlot::SetNextLineStyle(second_color, 2.5f);
                ImPlot::PlotLine(secondary_labels[selected_], times.data(), second.data(), count);
            }
            if (compare) {
                for (const auto& app : watched_) {
                    const auto track = std::ranges::find(snapshot->watched, app.identity, &ProcessHistory::identity);
                    if (track == snapshot->watched.end()) continue;
                    int n{};
                    for (const auto& point : track->points) {
                        times[n] = point.seconds - latest->seconds;
                        first[n++] = process_reading(point);
                    }
                    ImPlot::SetNextLineStyle(process_colors[app.color], 2.f);
                    ImPlot::SetNextMarkerStyle(ImPlotMarker_Circle, 2.f, process_colors[app.color], 0,
                                               process_colors[app.color]);
                    ImPlot::PlotLine(app.legend.c_str(), times.data(), first.data(), n);
                }
            }
            ImPlot::EndPlot();
        }
        ImGui::PopID();
    }

    bool activity() {
        const auto snapshot = snapshot_.load();
        heading("Process activity", 1.65f);
        ImGui::TextDisabled("Watch processes to compare their CPU and memory on Performance.");
        ImGui::SetNextItemWidth(340);
        if (ImGui::InputTextWithHint("##process-filter", "Search by process name or PID", search_.data(), search_.size()))
            focused_pid_.reset();
        ImGui::SameLine();
        ImGui::TextDisabled("%zu watched", watched_.size());
        ImGui::SameLine();
        ImGui::BeginDisabled(watched_.empty());
        const bool show_charts = ImGui::Button("Show on charts");
        ImGui::EndDisabled();
        if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
        if (!snapshot || !snapshot->process_snapshot) {
            ImGui::TextDisabled("Process readings are unavailable.");
            confirm_end(false);
            return show_charts;
        }
        const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable |
                           ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
        if (!ImGui::BeginTable("AppActivity", 8, flags, ImVec2(-1, -1))) return show_charts;
        ImGui::TableSetupColumn("Process", ImGuiTableColumnFlags_None, 2.7f);
        ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, 1.f);
        ImGui::TableSetupColumn("Memory", ImGuiTableColumnFlags_PreferSortDescending, 1.f);
        ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_None, .7f);
        ImGui::TableSetupColumn("Threads", ImGuiTableColumnFlags_None, .7f);
        ImGui::TableSetupColumn("Process I/O", ImGuiTableColumnFlags_PreferSortDescending, 1.15f);
        ImGui::TableSetupColumn("Watch", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, 62.f);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, 105.f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        auto* sort = ImGui::TableGetSortSpecs();
        if (snapshot != activity_snapshot_ || search_changed_ != search_.data() ||
            focused_pid_ != previous_focus_ || (sort && sort->SpecsDirty)) {
            activity_snapshot_ = snapshot;
            search_changed_ = search_.data();
            previous_focus_ = focused_pid_;
            visible_.clear();
            auto lower = [](std::string text) {
                for (auto& ch : text) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
                return text;
            };
            const auto term = lower(search_.data());
            for (const auto& app : snapshot->apps) {
                if (focused_pid_ ? app.pid == *focused_pid_ :
                    term.empty() || lower(app.name).contains(term) || std::to_string(app.pid).contains(term))
                    visible_.push_back(&app);
            }
            const auto column = sort && sort->SpecsCount ? sort->Specs[0].ColumnIndex : 1;
            const auto ascending = sort && sort->SpecsCount && sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            std::ranges::sort(visible_, [&](const App* a, const App* b) {
                if (column == 0 && a->name != b->name) return ascending ? a->name < b->name : a->name > b->name;
                const auto number = [column](const App* app) {
                    switch (column) {
                    case 1: return app->cpu;
                    case 2: return app->memory;
                    case 4: return static_cast<double>(app->threads);
                    case 5: return app->io;
                    default: return static_cast<double>(app->pid);
                    }
                };
                if (column != 0) {
                    const double left = number(a), right = number(b);
                    if (std::isfinite(left) != std::isfinite(right)) return std::isfinite(left);
                    if (std::isfinite(left) && left != right) return ascending ? left < right : left > right;
                }
                return a->pid < b->pid;
            });
            if (sort) sort->SpecsDirty = false;
        }
        bool confirm{};
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(visible_.size()));
        while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& app = *visible_[i];
            ImGui::PushID(static_cast<int>(app.pid));
            const auto watching = std::ranges::find(watched_, app.identity(), &WatchedApp::identity);
            bool checked = watching != watched_.end();
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (checked) ImGui::TextColored(process_colors[watching->color], "%s", app.name.c_str());
            else ImGui::TextUnformatted(app.name.c_str());
            ImGui::TableNextColumn();
            heat_cell(app.cpu / 20.);
            ImGui::TextUnformatted(value(app.cpu, "%").c_str());
            ImGui::TableNextColumn();
            heat_cell(app.memory / 1600.);
            ImGui::TextUnformatted(value(app.memory, "MiB").c_str());
            ImGui::TableNextColumn(); ImGui::Text("%lu", static_cast<unsigned long>(app.pid));
            ImGui::TableNextColumn(); ImGui::Text("%lu", static_cast<unsigned long>(app.threads));
            ImGui::TableNextColumn(); heat_cell(app.io / 10.);
            ImGui::TextUnformatted(value(app.io, "MiB/s").c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Read and write throughput across files, network and devices.");
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!app.creation || (!checked && watched_.size() == watch_limit));
            if (ImGui::Checkbox("##watch", &checked)) toggle_watch(app, checked);
            ImGui::EndDisabled();
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!app.creation || app.pid <= 4 || app.pid == GetCurrentProcessId());
            if (ImGui::SmallButton("End process...")) { pending_ = app; confirm = true; }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
        confirm_end(confirm);
        return show_charts;
    }

private:
    struct WatchedApp {
        ProcessIdentity identity;
        std::string label, legend;
        std::size_t color;
        std::int64_t start{};
    };

    static void heat_cell(double strength) {
        if (std::isfinite(strength) && strength > 0) {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                ImGui::ColorConvertFloat4ToU32(ImVec4(.15f,.63f,.60f,
                    static_cast<float>(std::clamp(strength, .025, 1.) * .23))));
        }
    }

    double process_reading(const ProcessPoint& point) const {
        if (selected_ == 0) return point.cpu;
        return show_total_ ? point.memory / 1024. : point.memory;
    }

    void publish_watches() {
        auto selection = std::make_shared<std::vector<WatchRequest>>();
        for (const auto& app : watched_) selection->push_back({app.identity, app.start});
        requested_.store(std::move(selection));
    }

    void toggle_watch(const App& app, bool checked) {
        const auto identity = app.identity();
        if (checked && watched_.size() < watch_limit && identity.creation &&
            std::ranges::find(watched_, identity, &WatchedApp::identity) == watched_.end()) {
            std::array<bool, watch_limit> used{};
            for (const auto& entry : watched_) used[entry.color] = true;
            const auto color = static_cast<std::size_t>(std::ranges::find(used, false) - used.begin());
            const auto pid = std::to_string(app.pid);
            auto display = app.name;
            std::ranges::replace(display, '#', ' ');
            const auto name = display + " (" + pid + ")";
            LARGE_INTEGER started{};
            QueryPerformanceCounter(&started);
            watched_.push_back({identity, name, name + "###" + pid + "-" + std::to_string(identity.creation),
                                color, started.QuadPart});
        } else if (!checked) {
            std::erase_if(watched_, [&](const auto& entry) { return entry.identity == identity; });
        }
        publish_watches();
    }

    void confirm_end(bool request) {
        if (request) ImGui::OpenPopup("End process?");
        if (!ImGui::BeginPopupModal("End process?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        if (pending_) {
            const auto& app = *pending_;
            ImGui::Text("End %s (PID %lu)?", app.name.c_str(), static_cast<unsigned long>(app.pid));
            ImGui::TextDisabled("Any unsaved work in this process may be lost.");
            ImGui::Spacing();
            if (ImGui::Button("Cancel", ImVec2(108, 0))) {
                pending_.reset();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            if (ImGui::Button("End process", ImVec2(108, 0)) && pending_) {
                const auto result = end_process(app.identity());
                const auto label = app.name + " (" + std::to_string(app.pid) + ")";
                switch (result.status) {
                case EndProcessStatus::ended: notice_ = "Ended " + label + "."; break;
                case EndProcessStatus::requested: notice_ = "Termination requested for " + label + "."; break;
                case EndProcessStatus::changed: notice_ = label + " exited or changed before confirmation."; break;
                case EndProcessStatus::protected_process:
                    notice_ = "Windows marks " + label + " as critical or protected."; break;
                case EndProcessStatus::invalid_target:
                    notice_ = label + " cannot be ended from TITAN."; break;
                case EndProcessStatus::windows_error:
                    notice_ = "Could not end " + label + ". " + utf8(windows_error(result.error)); break;
                }
                pending_.reset();
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    void draw_watched_transfer(const PerformanceSnapshot& snapshot) {
        const bool network = selected_ == 5;
        heading(network ? "Watched process network" : "Watched process I/O", 1.28f);
        if (watched_.empty()) {
            ImGui::TextDisabled("Select Watch next to a process in Process activity.");
            return;
        }
        if (network) {
            ImGui::TextDisabled("Observed TCP/UDP bytes from the latest five completed seconds of live trace data.");
            ImGui::RadioButton("Receive", &network_direction_, 0);
            ImGui::SameLine();
            ImGui::RadioButton("Send", &network_direction_, 1);
            if (!ui_network_ || ui_network_->finished || ui_network_->status)
                ImGui::TextDisabled("Start a live Balanced or Deep capture to see per-process network rates.");
            else if (ui_network_->trace.events_lost || ui_network_->trace.buffers_lost)
                ImGui::TextDisabled("ETW reported loss. Rates reflect the delivered records.");
        } else {
            ImGui::RadioButton("Physical disk", &io_direction_, 0);
            ImGui::SameLine();
            ImGui::RadioButton("All process I/O", &io_direction_, 1);
            if (io_direction_)
                ImGui::TextDisabled("Combined read and write throughput across files, devices and network I/O.");
            else {
                ImGui::TextDisabled("Observed physical transfers attributed through the issuing thread.");
                if (!ui_network_ || ui_network_->finished || ui_network_->status)
                    ImGui::TextDisabled("Start a live Balanced or Deep capture to see per-process disk transfers.");
                else if (ui_network_->trace.events_lost || ui_network_->trace.buffers_lost)
                    ImGui::TextDisabled("ETW reported loss. Rates reflect the delivered records.");
            }
        }
        if (snapshot.samples.empty()) return;
        const auto end = snapshot.samples.back().seconds;
        const auto reading = [&](const ProcessPoint& point) {
            return !network ? (io_direction_ ? point.io : point.disk) : network_direction_ ? point.tx : point.rx;
        };
        double high = network ? 1. : .05;
        for (const auto& track : snapshot.watched)
            for (const auto& point : track.points) {
                const double amount = reading(point);
                if (std::isfinite(amount) && point.seconds >= end - 60.) high = std::max(high, amount * 1.1);
            }
        ImGui::PushID(selected_);
        if (ImPlot::BeginPlot("##watch-transfer", ImVec2(-1, ImGui::GetContentRegionAvail().y),
                             ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect)) {
            ImPlot::SetupAxes(nullptr, network ? "KiB/s" : "MiB/s", ImPlotAxisFlags_Lock, ImPlotAxisFlags_Lock);
            ImPlot::SetupAxesLimits(-60., 0., 0., high, ImPlotCond_Always);
            ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f s");
            ImPlot::SetupLegend(ImPlotLocation_East, ImPlotLegendFlags_Outside);
            for (const auto& app : watched_) {
                const auto track = std::ranges::find(snapshot.watched, app.identity, &ProcessHistory::identity);
                if (track == snapshot.watched.end()) continue;
                std::array<double, history_limit> times{}, values{};
                int count{};
                for (const auto& point : track->points) {
                    times[count] = point.seconds - end;
                    values[count++] = reading(point);
                }
                ImPlot::SetNextLineStyle(process_colors[app.color], 2.f);
                ImPlot::SetNextMarkerStyle(ImPlotMarker_Circle, 2.f, process_colors[app.color], 0,
                                           process_colors[app.color]);
                ImPlot::PlotLine(app.legend.c_str(), times.data(), values.data(), count);
            }
            ImPlot::EndPlot();
        }
        ImGui::PopID();
    }

    struct WatchedRates { double disk{missing}, rx{missing}, tx{missing}; };
    static WatchedRates observed_rates(const Snapshot* source, const WatchRequest& watch) {
        if (!source || source->status || source->finished || source->trace.clock_type != 1 ||
            source->trace.clock_frequency <= 0 || !watch.start ||
            source->trace.origin <= 0) return {};
        const double end = std::floor(source->last);
        const auto watched_at = static_cast<double>(watch.start - source->trace.origin) /
            static_cast<double>(source->trace.clock_frequency);
        const auto disk_start = std::max({end - 5., source->process_disk_retained_from, watched_at});
        const auto net_start = std::max({end - 5., source->network_retained_from, watched_at});
        const auto belongs = [&](const auto& point, double start) {
            return point.pid == watch.identity.pid && point.raw >= watch.start &&
                point.seconds >= start && point.seconds < end;
        };
        WatchedRates rates;
        if (end - disk_start >= 1.) {
            double disk{};
            for (const auto& point : source->process_disks)
                if (belongs(point, disk_start)) disk += static_cast<double>(point.bytes);
            rates.disk = disk / (mib * (end - disk_start));
        }
        if (end - net_start >= 1.) {
            double rx{}, tx{};
            for (const auto& point : source->network)
                if (belongs(point, net_start)) (point.incoming ? rx : tx) += static_cast<double>(point.bytes);
            rates.rx = rx / (1024. * (end - net_start));
            rates.tx = tx / (1024. * (end - net_start));
        }
        return rates;
    }

    void sample_watches(PerformanceSnapshot& snapshot, std::vector<ProcessHistory>& histories) {
        const auto wanted = requested_.load();
        const auto network = network_source_.load();
        if (!wanted || wanted->empty()) { histories.clear(); return; }
        std::erase_if(histories, [&](const auto& history) {
            return std::ranges::find(*wanted, history.identity, &WatchRequest::identity) == wanted->end();
        });
        for (const auto& watch : *wanted) {
            const auto identity = watch.identity;
            auto track = std::ranges::find(histories, identity, &ProcessHistory::identity);
            if (track == histories.end()) track = histories.insert(histories.end(), ProcessHistory{identity, {}, false});
            const auto found = std::ranges::find_if(snapshot.apps, [&](const App& app) {
                return app.identity() == identity;
            });
            track->visible = snapshot.process_snapshot && found != snapshot.apps.end();
            const auto rates = track->visible ? observed_rates(network.get(), watch) : WatchedRates{};
            track->points.push_back({snapshot.samples.back().seconds,
                track->visible ? found->cpu : missing, track->visible ? found->memory : missing,
                track->visible ? found->io : missing, rates.disk, rates.rx, rates.tx});
            if (track->points.size() > history_limit) track->points.pop_front();
        }
        snapshot.watched = histories;
    }

    void run(std::stop_token stop) noexcept {
        try {
            SystemCounters counters;
            std::unordered_map<DWORD, Timing> prior;
            std::deque<Sample> samples;
            std::vector<ProcessHistory> histories;
            auto last = Clock::now();
            const auto origin = last;
            std::mutex mutex;
            std::condition_variable_any wait;
            std::unique_lock lock(mutex);
            while (!stop.stop_requested()) {
                const auto now = Clock::now();
                const auto interval = std::chrono::duration<double>(now - last).count();
                last = now;
                samples.push_back(counters.sample(std::chrono::duration<double>(now - origin).count(), interval));
                if (samples.size() > history_limit) samples.pop_front();
                auto result = std::make_shared<PerformanceSnapshot>();
                result->cores = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
                result->samples = samples;
                result->process_snapshot = process_activity(*result, prior, interval);
                sample_watches(*result, histories);
                snapshot_.store(std::move(result));
                wait.wait_until(lock, stop, now + std::chrono::seconds(1), [] { return false; });
            }
        } catch (...) {
            snapshot_.store({});
        }
    }

    std::atomic<std::shared_ptr<const PerformanceSnapshot>> snapshot_;
    std::atomic<std::shared_ptr<const std::vector<WatchRequest>>> requested_;
    std::atomic<std::shared_ptr<const Snapshot>> network_source_;
    std::shared_ptr<const Snapshot> ui_network_;
    std::shared_ptr<const PerformanceSnapshot> activity_snapshot_;
    std::vector<const App*> visible_;
    std::array<char, 128> search_{};
    std::string search_changed_;
    std::vector<WatchedApp> watched_;
    std::vector<std::uint32_t> startup_watches_;
    std::optional<App> pending_;
    std::optional<std::uint32_t> focused_pid_, previous_focus_;
    std::string notice_;
    bool show_total_{true};
    int selected_{};
    int network_direction_{};
    int io_direction_{};
    std::jthread worker_;
};

Performance::Performance() : impl_(std::make_unique<Impl>()) {}
Performance::~Performance() = default;
void Performance::draw_overview(std::span<const DiskRate> disk_rates, bool disk_loss, bool disk_capture) {
    impl_->overview(disk_rates, disk_loss, disk_capture);
}
bool Performance::draw_activity() { return impl_->activity(); }
void Performance::find_process(std::uint32_t pid) { impl_->find_process(pid); }
void Performance::show_disk() { impl_->show_disk(); }
void Performance::set_network_source(std::shared_ptr<const Snapshot> source) { impl_->set_network_source(std::move(source)); }
void Performance::request_watch(std::uint32_t pid) { impl_->request_watch(pid); }
bool Performance::ready() const { return impl_->ready(); }
std::size_t Performance::ready_watches() const { return impl_->ready_watches(); }
bool Performance::watched_transfers_ready() const { return impl_->watched_transfers_ready(); }
}

