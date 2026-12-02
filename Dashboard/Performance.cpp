#include "Dashboard/Performance.hpp"
#include "Dashboard/ProcessActions.hpp"
#include "Dashboard/ExecutionActions.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/ProcessIcons.hpp"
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
#include <utility>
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
    std::wstring path;
    DWORD pid{}, threads{};
    double cpu{missing}, memory{missing}, io{missing};
    std::uint64_t creation{};
    std::int64_t first_observed{};
    ProcessIdentity identity() const { return {pid, creation}; }
};
struct ProcessPoint {
    double seconds, cpu, memory, io{missing}, disk{missing}, rx{missing}, tx{missing};
    double disk_read{missing}, disk_write{missing}, read_iops{missing}, write_iops{missing};
};
struct ThreadSample {
    DWORD tid{};
    std::uint64_t creation{}, kernel{}, user{}, cycles{};
    LONG base_priority{};
    std::string name;
    double cpu{missing};
    bool cycles_known{};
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
    ProcessHistory detail;
    std::vector<ThreadSample> threads;
    DWORD thread_error{};
    unsigned cores{};
    bool process_snapshot{};
};
struct Timing {
    std::uint64_t creation, time;
    std::uint64_t read{}, write{};
    bool io_known{};
    std::wstring path;
    std::int64_t first_observed{};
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
        App app{utf8(entry.szExeFile), {}, entry.th32ProcessID, entry.cntThreads};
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
                const auto old = prior.find(app.pid);
                if (old != prior.end() && old->second.creation == current.creation) {
                    current.first_observed = old->second.first_observed;
                } else {
                    LARGE_INTEGER now{};
                    QueryPerformanceCounter(&now);
                    current.first_observed = now.QuadPart;
                }
                app.first_observed = current.first_observed;
                if (old != prior.end() && old->second.creation == current.creation && !old->second.path.empty()) {
                    current.path = old->second.path;
                } else {
                    std::wstring path(32768, L'\0');
                    DWORD size = static_cast<DWORD>(path.size());
                    if (QueryFullProcessImageNameW(process, 0, path.data(), &size)) {
                        path.resize(size);
                        current.path = std::move(path);
                    }
                }
                app.path = current.path;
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
                next.emplace(app.pid, std::move(current));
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

void sample_threads(PerformanceSnapshot& output, ProcessIdentity identity, std::vector<ThreadSample>& prior,
                    double interval) {
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (list == INVALID_HANDLE_VALUE) { output.thread_error = GetLastError(); return; }
    struct Close {
        HANDLE value;
        ~Close() { if (value) CloseHandle(value); }
    } snapshot{list}, process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, identity.pid)};
    DWORD error = ERROR_SUCCESS;
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!process.value || !GetProcessTimes(process.value, &creation, &exit, &kernel, &user)) {
        output.thread_error = GetLastError();
        return;
    }
    if (filetime_ticks(creation) != identity.creation || WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT) {
        output.thread_error = ERROR_NOT_FOUND;
        return;
    }
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(list, &entry)) {
        do {
            if (entry.th32OwnerProcessID != identity.pid) continue;
            ThreadSample row;
            row.tid = entry.th32ThreadID;
            row.base_priority = entry.tpBasePri;
            Close thread{OpenThread(THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, row.tid)};
            if (thread.value && GetProcessIdOfThread(thread.value) == identity.pid &&
                GetThreadTimes(thread.value, &creation, &exit, &kernel, &user) &&
                WaitForSingleObject(thread.value, 0) == WAIT_TIMEOUT) {
                row.creation = filetime_ticks(creation);
                row.kernel = filetime_ticks(kernel);
                row.user = filetime_ticks(user);
                row.cycles_known = QueryThreadCycleTime(thread.value, &row.cycles) != FALSE;
                PWSTR description{};
                if (SUCCEEDED(GetThreadDescription(thread.value, &description)) && description) {
                    row.name = utf8(description);
                    LocalFree(description);
                }
                const auto old = std::ranges::find(prior, row.tid, &ThreadSample::tid);
                if (old != prior.end() && row.creation == old->creation && interval > 0 &&
                    row.kernel >= old->kernel && row.user >= old->user) {
                    const auto elapsed = (row.kernel - old->kernel) + (row.user - old->user);
                    row.cpu = std::clamp(static_cast<double>(elapsed) / (100'000. * interval), 0., 100.);
                }
            }
            output.threads.push_back(std::move(row));
        } while (Thread32Next(list, &entry));
        error = GetLastError();
    } else error = GetLastError();
    if (error != ERROR_NO_MORE_FILES) output.thread_error = error;
    if (WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT) {
        output.threads.clear();
        output.thread_error = ERROR_NOT_FOUND;
    }
    prior = output.threads;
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

    void set_device(ID3D11Device* device) {
        if (!icons_) icons_ = std::make_unique<ProcessIcons>(device);
    }

    void inspect(std::uint32_t pid, bool live_packets) {
        inspect_pid_ = pid;
        inspect_packets_ = live_packets;
    }

    bool detail_ready() const {
        const auto snapshot = snapshot_.load();
        return snapshot && detail_app_ && snapshot->detail.identity == detail_app_->identity() &&
            snapshot->detail.visible && !snapshot->detail.points.empty() &&
            std::ranges::any_of(snapshot->threads, [](const auto& thread) { return thread.creation != 0; });
    }

    bool detail_transfers_ready() const {
        const auto snapshot = snapshot_.load();
        if (!snapshot || !detail_app_ || snapshot->detail.identity != detail_app_->identity()) return false;
        const auto& points = snapshot->detail.points;
        return std::ranges::any_of(points, [](const auto& point) { return point.disk_write > 0. && point.write_iops > 0.; })
            && std::ranges::any_of(points, [](const auto& point) { return point.rx > 0. && point.tx > 0.; });
    }

    std::optional<PacketTarget> take_packet_target() {
        return std::exchange(packet_target_, {});
    }

    bool ready() const {
        const auto snapshot = snapshot_.load();
        return snapshot && snapshot->samples.size() > 1 && snapshot->process_snapshot &&
            !snapshot->apps.empty() && std::isfinite(snapshot->samples.back().metrics[0].primary) &&
            std::isfinite(snapshot->samples.back().metrics[1].primary);
    }

    void find_process(std::uint32_t pid) {
        close_details();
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
        if (auto result = action_result_.exchange({})) notice_ = *result;
        if (snapshot && inspect_pid_) {
            const auto app = std::ranges::find(snapshot->apps, *inspect_pid_, &App::pid);
            if (app != snapshot->apps.end()) {
                open_details(*app);
                if (inspect_packets_ && app->creation) packet_target_ = PacketTarget{app->identity(), app->name};
                inspect_packets_ = false;
                inspect_pid_.reset();
            }
        }
        if (detail_app_) {
            draw_process_details(snapshot.get());
            confirm_action();
            return false;
        }
        heading("Process activity", 1.65f);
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
            confirm_action();
            return show_charts;
        }
        std::erase_if(selection_, [&](const ProcessIdentity& identity) {
            return std::ranges::none_of(snapshot->apps, [&](const App& app) { return app.identity() == identity; });
        });
        if (ImGui::Button("Select all results") ||
            (!ImGui::GetIO().WantTextInput && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A))) {
            select_all_ = true;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(selection_.empty());
        if (ImGui::Button("Clear selection")) selection_.clear();
        ImGui::SameLine();
        if (ImGui::Button("Actions")) ImGui::OpenPopup("##process-actions");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%zu selected", selection_.size());
        const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable |
                           ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
        if (!ImGui::BeginTable("AppActivityV2", 8, flags, ImVec2(-1, -1))) return show_charts;
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, 28.f);
        ImGui::TableSetupColumn("Process", ImGuiTableColumnFlags_None, 2.7f);
        ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, 1.f);
        ImGui::TableSetupColumn("Memory", ImGuiTableColumnFlags_PreferSortDescending, 1.f);
        ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_None, .7f);
        ImGui::TableSetupColumn("Threads", ImGuiTableColumnFlags_None, .7f);
        ImGui::TableSetupColumn("Process I/O", ImGuiTableColumnFlags_PreferSortDescending, 1.15f);
        ImGui::TableSetupColumn("Watch", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, 62.f);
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
            const auto column = sort && sort->SpecsCount ? sort->Specs[0].ColumnIndex - 1 : 1;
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
        if (select_all_) {
            selection_.clear();
            selection_.reserve(visible_.size());
            for (const auto* app : visible_) selection_.push_back(app->identity());
            select_all_ = false;
        }
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(visible_.size()));
        while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& app = *visible_[i];
            ImGui::PushID(static_cast<int>(app.pid));
            const auto watching = std::ranges::find(watched_, app.identity(), &WatchedApp::identity);
            bool checked = watching != watched_.end();
            bool selected = is_selected(app.identity());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##select", &selected)) {
                if (ImGui::GetIO().KeyShift) select_range(i);
                else {
                    if (selected) selection_.push_back(app.identity());
                    else std::erase(selection_, app.identity());
                    selection_anchor_ = app.identity();
                }
            }
            ImGui::TableNextColumn();
            if (icons_) { icons_->draw(app.path); ImGui::SameLine(); }
            if (checked) ImGui::PushStyleColor(ImGuiCol_Text, process_colors[watching->color]);
            auto label = app.name;
            std::ranges::replace(label, '#', ' ');
            label += "###process";
            if (ImGui::Selectable(label.c_str(), is_selected(app.identity()), ImGuiSelectableFlags_SpanAllColumns)) {
                if (ImGui::GetIO().KeyShift) select_range(i);
                else if (ImGui::GetIO().KeyCtrl) {
                    if (is_selected(app.identity())) std::erase(selection_, app.identity());
                    else selection_.push_back(app.identity());
                    selection_anchor_ = app.identity();
                } else open_details(app);
            }
            if (checked) ImGui::PopStyleColor();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                if (!is_selected(app.identity())) selection_ = {app.identity()};
                selection_anchor_ = app.identity();
                context_app_ = app;
                context_requested_ = true;
            }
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
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (context_requested_) {
            ImGui::OpenPopup("##process-menu");
            context_requested_ = false;
        }
        if (ImGui::BeginPopup("##process-menu")) {
            process_menu(*snapshot, context_app_ ? &*context_app_ : nullptr);
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##process-actions")) {
            process_menu(*snapshot, nullptr);
            ImGui::EndPopup();
        }
        confirm_action();
        return show_charts;
    }

private:
    enum class Action { end, suspend, resume };
    struct ActionRequest {
        Action action;
        std::vector<App> apps;
        std::optional<ThreadIdentity> thread;
    };

    static bool actionable(const App& app) {
        return app.creation && app.pid > 4 && app.pid != GetCurrentProcessId();
    }

    bool is_selected(ProcessIdentity identity) const {
        return std::ranges::find(selection_, identity) != selection_.end();
    }

    void select_range(int row) {
        const auto anchor = std::ranges::find_if(visible_, [&](const App* item) {
            return selection_anchor_ == item->identity();
        });
        const auto start = anchor == visible_.end() ? row : static_cast<int>(anchor - visible_.begin());
        selection_.clear();
        for (auto index = std::min(start, row); index <= std::max(start, row); ++index)
            selection_.push_back(visible_[index]->identity());
        selection_anchor_ = visible_[start]->identity();
    }

    void open_details(const App& app) {
        detail_app_ = app;
        if (app.creation) detail_request_.store(std::make_shared<WatchRequest>(WatchRequest{app.identity(), app.first_observed}));
        else detail_request_.store({});
        thread_context_.reset();
    }

    void close_details() {
        detail_app_.reset();
        detail_request_.store({});
        thread_context_.reset();
    }

    void process_menu(const PerformanceSnapshot& snapshot, const App* context) {
        if (context && ImGui::MenuItem("Process details")) open_details(*context);
        if (context && ImGui::MenuItem("Live packets...", nullptr, false, context->creation != 0))
            packet_target_ = PacketTarget{context->identity(), context->name};
        std::vector<App> targets;
        for (const auto& app : snapshot.apps)
            if (actionable(app) && is_selected(app.identity())) targets.push_back(app);
        execution_menu(targets);
        ImGui::Separator();
        if (ImGui::MenuItem("Select all results", "Ctrl+A")) select_all_ = true;
        if (ImGui::MenuItem("Clear selection", nullptr, false, !selection_.empty())) selection_.clear();
    }

    void execution_menu(const std::vector<App>& targets) {
        if (action_busy_.load()) {
            ImGui::TextDisabled("Processing actions...");
            return;
        }
        std::vector<App> suspended;
        std::vector<App> running;
        for (const auto& app : targets) {
            if (execution_.owns_suspend(app.identity())) suspended.push_back(app);
            else running.push_back(app);
        }
        if (ImGui::MenuItem("Suspend...", nullptr, false, !running.empty()))
            queue_action({Action::suspend, std::move(running), {}});
        if (ImGui::MenuItem("Resume suspended", nullptr, false, !suspended.empty()))
            queue_action({Action::resume, std::move(suspended), {}});
        if (ImGui::MenuItem("End process...", nullptr, false, !targets.empty()))
            queue_action({Action::end, targets, {}});
    }

    void queue_action(ActionRequest request) {
        if (request.action == Action::resume) start_action(std::move(request));
        else {
            pending_ = std::move(request);
            confirm_requested_ = true;
        }
    }

    void start_action(ActionRequest request) {
        if (action_busy_.exchange(true)) return;
        notice_ = "Processing actions...";
        try {
            action_worker_ = std::jthread([this, request = std::move(request)] {
                try {
                    action_result_.store(std::make_shared<std::string>(perform_action(request)));
                } catch (...) {
                    action_result_.store(action_failure_);
                }
                action_busy_.store(false);
            });
        } catch (...) {
            action_busy_.store(false);
            notice_ = *action_failure_;
        }
    }

    std::string perform_action(const ActionRequest& request) {
        std::size_t done{}, failed{};
        std::string errors;
        const auto result_for = [&](bool ok, DWORD error, const std::string& name) {
            if (ok) { ++done; return; }
            if (++failed <= 3) {
                if (!errors.empty()) errors += "\n";
            errors += name + " - " + utf8(windows_error(error ? error : ERROR_ACCESS_DENIED));
            }
        };
        if (request.thread) {
            const auto outcome = request.action == Action::suspend ?
                execution_.suspend(*request.thread) : execution_.resume(*request.thread);
            result_for(static_cast<bool>(outcome), outcome.error, "Thread " + std::to_string(request.thread->tid));
        }
        for (const auto& app : request.apps) {
            const auto name = app.name + " (" + std::to_string(app.pid) + ")";
            if (request.action == Action::end) {
                const auto outcome = end_process(app.identity());
                const auto accepted = outcome.status == EndProcessStatus::ended || outcome.status == EndProcessStatus::requested;
                DWORD error = outcome.error;
                if (outcome.status == EndProcessStatus::changed) error = ERROR_NOT_FOUND;
                result_for(accepted, error, name);
            } else {
                const auto outcome = request.action == Action::suspend ?
                    execution_.suspend(app.identity()) : execution_.resume(app.identity());
                result_for(static_cast<bool>(outcome), outcome.error, name);
            }
        }
        const char* text = request.action == Action::end ? "End requests accepted" :
            request.action == Action::suspend ? "Suspended" : "Resumed";
        auto notice = text + std::string(" - ") + std::to_string(done);
        if (failed) notice += ", failed " + std::to_string(failed) + "\n" + errors;
        return notice;
    }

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

    void confirm_action() {
        if (confirm_requested_) {
            ImGui::OpenPopup("Confirm action");
            confirm_requested_ = false;
        }
        if (!ImGui::BeginPopupModal("Confirm action", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        if (pending_) {
            const auto& request = *pending_;
            const bool ending = request.action == Action::end;
            const char* verb = ending ? "End" : "Suspend";
            if (request.thread) ImGui::Text("%s thread %lu?", verb, static_cast<unsigned long>(request.thread->tid));
            else if (request.apps.size() == 1) {
                const auto& app = request.apps.front();
                ImGui::Text("%s %s (PID %lu)?", verb, app.name.c_str(), static_cast<unsigned long>(app.pid));
            } else ImGui::Text("%s %zu selected processes?", verb, request.apps.size());
            ImGui::TextDisabled(ending ? "Unsaved work may be lost." : "A suspended thread can hold locks and stall other work.");
            ImGui::Spacing();
            if (ImGui::Button("Cancel", ImVec2(108, 0))) {
                pending_.reset();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            if (ImGui::Button(verb, ImVec2(108, 0)) && pending_) {
                start_action(std::move(*pending_));
                pending_.reset();
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    void draw_process_details(const PerformanceSnapshot* snapshot) {
        if (ImGui::Button("Back to processes")) { close_details(); return; }
        const auto& app = *detail_app_;
        ImGui::SameLine();
        if (ImGui::Button("Actions")) ImGui::OpenPopup("##detail-actions");
        if (ImGui::BeginPopup("##detail-actions")) {
            execution_menu(actionable(app) ? std::vector<App>{app} : std::vector<App>{});
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        bool watching = std::ranges::find(watched_, app.identity(), &WatchedApp::identity) != watched_.end();
        ImGui::BeginDisabled(!app.creation || (!watching && watched_.size() == watch_limit));
        if (ImGui::Checkbox("Watch on Performance", &watching)) toggle_watch(app, watching);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!app.creation);
        if (ImGui::Button("Live packets...")) packet_target_ = PacketTarget{app.identity(), app.name};
        ImGui::EndDisabled();
        ImGui::Spacing();
        if (icons_) { icons_->draw(app.path); ImGui::SameLine(); }
        heading(app.name.c_str(), 1.65f);
        ImGui::TextDisabled("PID %lu", static_cast<unsigned long>(app.pid));
        if (!app.path.empty()) ImGui::TextWrapped("%s", utf8(app.path).c_str());
        if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
        if (!app.creation) {
            ImGui::TextDisabled("Windows did not make this process instance available.");
            return;
        }
        if (!snapshot || snapshot->detail.identity != app.identity()) {
            ImGui::TextDisabled("Reading process metrics and threads...");
            return;
        }
        const auto& detail = snapshot->detail;
        if (!detail.visible) ImGui::TextDisabled("This process instance is no longer available.");
        const auto latest = detail.points.empty() || !detail.visible ? ProcessPoint{0., missing, missing} : detail.points.back();
        if (ImGui::BeginTable("ProcessMetrics", 4, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextColumn();
            heading("CPU and memory", 1.10f);
            ImGui::Text("CPU  %s", value(latest.cpu, "%").c_str());
            ImGui::Text("Working set  %s", value(latest.memory, "MiB").c_str());
            ImGui::TableNextColumn();
            heading("Physical disk", 1.10f);
            ImGui::Text("Read  %s", value(latest.disk_read, "MiB/s").c_str());
            ImGui::Text("Write  %s", value(latest.disk_write, "MiB/s").c_str());
            ImGui::TableNextColumn();
            heading("Disk IOPS", 1.10f);
            ImGui::Text("Read  %s", value(latest.read_iops, "ops/s").c_str());
            ImGui::Text("Write  %s", value(latest.write_iops, "ops/s").c_str());
            ImGui::TableNextColumn();
            heading("TCP/UDP traffic", 1.10f);
            ImGui::Text("Received  %s", value(latest.rx, "KiB/s").c_str());
            ImGui::Text("Sent  %s", value(latest.tx, "KiB/s").c_str());
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Disk and network use observed ETW records from up to five completed seconds.");
        if (ui_network_ && (ui_network_->trace.events_lost || ui_network_->trace.buffers_lost ||
                            ui_network_->trace.live_delivery_lost))
            ImGui::TextDisabled("This capture reported loss. Transfer rates may be partial.");
        draw_process_history(detail);
        draw_threads(*snapshot, app);
    }

    void draw_process_history(const ProcessHistory& detail) {
        struct Series {
            const char* title;
            const char* unit;
            const char* first;
            double ProcessPoint::*reading;
            const char* second{};
            double ProcessPoint::*comparison{};
        };
        constexpr Series series[] = {
            {"CPU", "%", "CPU", &ProcessPoint::cpu},
            {"Memory", "MiB", "Working set", &ProcessPoint::memory},
            {"Disk throughput", "MiB/s", "Read", &ProcessPoint::disk_read, "Write", &ProcessPoint::disk_write},
            {"Disk IOPS", "ops/s", "Read", &ProcessPoint::read_iops, "Write", &ProcessPoint::write_iops},
            {"Network", "KiB/s", "Received", &ProcessPoint::rx, "Sent", &ProcessPoint::tx},
            {"All process I/O", "MiB/s", "Read and write", &ProcessPoint::io},
        };
        if (!ImGui::BeginTabBar("ProcessHistory")) return;
        for (const auto& plot : series) {
            if (!ImGui::BeginTabItem(plot.title)) continue;
            if (!detail.points.empty()) {
                std::array<double, history_limit> time{}, first{}, second{};
                int count{};
                double peak = .01;
                for (const auto& point : detail.points) {
                    time[count] = point.seconds - detail.points.back().seconds;
                    first[count] = point.*plot.reading;
                    second[count] = plot.comparison ? point.*plot.comparison : missing;
                    peak = std::max({peak, first[count], second[count]});
                    ++count;
                }
                const float height = std::clamp(ImGui::GetContentRegionAvail().y * .42f, 115.f, 230.f);
                if (ImPlot::BeginPlot("##process-history", ImVec2(-1, height), ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect)) {
                    ImPlot::SetupAxes(nullptr, plot.unit, ImPlotAxisFlags_Lock, ImPlotAxisFlags_Lock);
                    ImPlot::SetupAxesLimits(-60., 0., 0., plot.reading == &ProcessPoint::cpu ? 100. : peak * 1.1, ImPlotCond_Always);
                    ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f s");
                    ImPlot::SetNextLineStyle(colors[0], 2.f);
                    ImPlot::PlotLine(plot.first, time.data(), first.data(), count);
                    if (plot.second) {
                        ImPlot::SetNextLineStyle(second_color, 2.f);
                        ImPlot::PlotLine(plot.second, time.data(), second.data(), count);
                    }
                    ImPlot::EndPlot();
                }
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    void draw_threads(const PerformanceSnapshot& snapshot, const App& app) {
        heading("Threads", 1.20f);
        ImGui::SameLine();
        ImGui::TextDisabled("%zu live · CPU share of one logical processor", snapshot.threads.size());
        if (snapshot.thread_error && snapshot.thread_error != ERROR_NOT_FOUND) {
            ImGui::TextWrapped("%s", utf8(windows_error(snapshot.thread_error)).c_str());
        }
        constexpr auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY |
            ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
        if (ImGui::BeginTable("ProcessThreads", 8, flags, ImVec2(-1, -1))) {
            ImGui::TableSetupColumn("Thread ID", 0, .8f);
            ImGui::TableSetupColumn("Description", 0, 2.0f);
            ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, .7f);
            ImGui::TableSetupColumn("Kernel", ImGuiTableColumnFlags_PreferSortDescending, .8f);
            ImGui::TableSetupColumn("User", ImGuiTableColumnFlags_PreferSortDescending, .8f);
            ImGui::TableSetupColumn("Cycles", ImGuiTableColumnFlags_PreferSortDescending, 1.f);
            ImGui::TableSetupColumn("Base priority", 0, 1.f);
            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_NoSort, 1.1f);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            std::vector<const ThreadSample*> rows;
            for (const auto& row : snapshot.threads) rows.push_back(&row);
            const auto* sort = ImGui::TableGetSortSpecs();
            const auto index = sort && sort->SpecsCount ? sort->Specs[0].ColumnIndex : 2;
            const bool ascending = sort && sort->SpecsCount && sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            std::ranges::sort(rows, [&](const ThreadSample* a, const ThreadSample* b) {
                if (index == 1 && a->name != b->name) return ascending ? a->name < b->name : a->name > b->name;
                const auto numeric = [index](const ThreadSample* row) -> double {
                    switch (index) {
                    case 2: return row->cpu;
                    case 3: return row->creation ? static_cast<double>(row->kernel) : missing;
                    case 4: return row->creation ? static_cast<double>(row->user) : missing;
                    case 5: return row->cycles_known ? static_cast<double>(row->cycles) : missing;
                    case 6: return row->base_priority;
                    default: return row->tid;
                    }
                };
                const auto left = numeric(a), right = numeric(b);
                if (std::isfinite(left) != std::isfinite(right)) return std::isfinite(left);
                if (std::isfinite(left) && left != right) return ascending ? left < right : left > right;
                return a->tid < b->tid;
            });
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(rows.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& row = *rows[i];
                const ThreadIdentity identity{app.identity(), row.tid, row.creation};
                const bool held = row.creation && !action_busy_.load() && execution_.owns_suspend(identity);
                ImGui::PushID(static_cast<int>(row.tid));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(std::to_string(row.tid).c_str(), thread_context_ == identity,
                                      ImGuiSelectableFlags_SpanAllColumns)) thread_context_ = identity;
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    thread_context_ = identity;
                    thread_menu_requested_ = true;
                }
                ImGui::TableNextColumn();
                if (row.name.empty()) ImGui::TextDisabled(row.creation ? "Unnamed" : "Unavailable");
                else ImGui::TextUnformatted(row.name.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(value(row.cpu, "%").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(value(row.creation ? row.kernel / 10000. : missing, "ms").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(value(row.creation ? row.user / 10000. : missing, "ms").c_str());
                ImGui::TableNextColumn();
                if (row.cycles_known) ImGui::Text("%llu", static_cast<unsigned long long>(row.cycles));
                else ImGui::TextDisabled("Unavailable");
                ImGui::TableNextColumn(); ImGui::Text("%ld", row.base_priority);
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", held ? "Suspended by TITAN" : row.creation ? "Observed" : "Query restricted");
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (thread_menu_requested_) {
            ImGui::OpenPopup("##thread-actions");
            thread_menu_requested_ = false;
        }
        if (ImGui::BeginPopup("##thread-actions")) {
            if (thread_context_) {
                const auto id = *thread_context_;
                const bool busy = action_busy_.load();
                const bool held = id.creation_time && !busy && execution_.owns_suspend(id);
                if (ImGui::MenuItem("Suspend thread...", nullptr, false, !busy && actionable(app) && id.creation_time && !held))
                    queue_action({Action::suspend, {}, id});
                if (ImGui::MenuItem("Resume thread", nullptr, false, held))
                    queue_action({Action::resume, {}, id});
            }
            ImGui::EndPopup();
        }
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

    struct WatchedRates {
        double disk{missing}, rx{missing}, tx{missing};
        double disk_read{missing}, disk_write{missing}, read_iops{missing}, write_iops{missing};
    };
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
            double read{}, write{}, reads{}, writes{};
            for (const auto& point : source->process_disks) {
                if (!belongs(point, disk_start)) continue;
                (point.write ? write : read) += static_cast<double>(point.bytes);
                (point.write ? writes : reads) += 1.;
            }
            const auto time = end - disk_start;
            rates.disk_read = read / (mib * time);
            rates.disk_write = write / (mib * time);
            rates.disk = rates.disk_read + rates.disk_write;
            rates.read_iops = reads / time;
            rates.write_iops = writes / time;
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

    void sample_detail(PerformanceSnapshot& snapshot, ProcessHistory& history,
                       std::vector<ThreadSample>& threads, double interval) {
        const auto request = detail_request_.load();
        if (!request) {
            history = {};
            threads.clear();
            return;
        }
        if (history.identity != request->identity) {
            history = {request->identity, {}, false};
            threads.clear();
        }
        const auto app = std::ranges::find_if(snapshot.apps, [&](const App& row) {
            return row.identity() == request->identity;
        });
        history.visible = snapshot.process_snapshot && app != snapshot.apps.end();
        if (history.visible) {
            const auto source = network_source_.load();
            const auto rates = observed_rates(source.get(), *request);
            history.points.push_back({snapshot.samples.back().seconds, app->cpu, app->memory, app->io,
                rates.disk, rates.rx, rates.tx, rates.disk_read, rates.disk_write, rates.read_iops, rates.write_iops});
            if (history.points.size() > history_limit) history.points.pop_front();
            sample_threads(snapshot, request->identity, threads, interval);
        }
        snapshot.detail = history;
    }

    void run(std::stop_token stop) noexcept {
        try {
            SystemCounters counters;
            std::unordered_map<DWORD, Timing> prior;
            std::deque<Sample> samples;
            std::vector<ProcessHistory> histories;
            ProcessHistory detail;
            std::vector<ThreadSample> threads;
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
                sample_detail(*result, detail, threads, interval);
                snapshot_.store(std::move(result));
                wait.wait_until(lock, stop, now + std::chrono::seconds(1), [] { return false; });
            }
        } catch (...) {
            snapshot_.store({});
        }
    }

    std::atomic<std::shared_ptr<const PerformanceSnapshot>> snapshot_;
    std::atomic<std::shared_ptr<const std::vector<WatchRequest>>> requested_;
    std::atomic<std::shared_ptr<const WatchRequest>> detail_request_;
    std::atomic<std::shared_ptr<const Snapshot>> network_source_;
    std::shared_ptr<const Snapshot> ui_network_;
    std::shared_ptr<const PerformanceSnapshot> activity_snapshot_;
    std::vector<const App*> visible_;
    std::array<char, 128> search_{};
    std::string search_changed_;
    std::vector<WatchedApp> watched_;
    std::vector<std::uint32_t> startup_watches_;
    std::unique_ptr<ProcessIcons> icons_;
    ExecutionActions execution_;
    std::vector<ProcessIdentity> selection_;
    std::optional<ProcessIdentity> selection_anchor_;
    std::optional<App> context_app_, detail_app_;
    std::optional<PacketTarget> packet_target_;
    std::optional<ThreadIdentity> thread_context_;
    std::optional<ActionRequest> pending_;
    bool select_all_{}, context_requested_{}, confirm_requested_{}, thread_menu_requested_{};
    std::optional<std::uint32_t> focused_pid_, previous_focus_, inspect_pid_;
    bool inspect_packets_{};
    std::string notice_;
    bool show_total_{true};
    int selected_{};
    int network_direction_{};
    int io_direction_{};
    std::atomic_bool action_busy_{};
    std::atomic<std::shared_ptr<const std::string>> action_result_;
    const std::shared_ptr<const std::string> action_failure_ =
        std::make_shared<const std::string>("TITAN could not complete the action batch.");
    std::jthread action_worker_;
    std::jthread worker_;
};

Performance::Performance() : impl_(std::make_unique<Impl>()) {}
Performance::~Performance() = default;
void Performance::set_device(ID3D11Device* device) { impl_->set_device(device); }
void Performance::inspect(std::uint32_t pid, bool live_packets) { impl_->inspect(pid, live_packets); }
bool Performance::detail_ready() const { return impl_->detail_ready(); }
bool Performance::detail_transfers_ready() const { return impl_->detail_transfers_ready(); }
void Performance::draw_overview(std::span<const DiskRate> disk_rates, bool disk_loss, bool disk_capture) {
    impl_->overview(disk_rates, disk_loss, disk_capture);
}
bool Performance::draw_activity() { return impl_->activity(); }
std::optional<PacketTarget> Performance::take_packet_target() { return impl_->take_packet_target(); }
void Performance::find_process(std::uint32_t pid) { impl_->find_process(pid); }
void Performance::show_disk() { impl_->show_disk(); }
void Performance::set_network_source(std::shared_ptr<const Snapshot> source) { impl_->set_network_source(std::move(source)); }
void Performance::request_watch(std::uint32_t pid) { impl_->request_watch(pid); }
bool Performance::ready() const { return impl_->ready(); }
std::size_t Performance::ready_watches() const { return impl_->ready_watches(); }
bool Performance::watched_transfers_ready() const { return impl_->watched_transfers_ready(); }
}

