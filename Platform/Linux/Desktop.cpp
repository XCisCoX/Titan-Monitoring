#include "Monitor.hpp"
#include "Dashboard/Theme.hpp"
#include "Shared/Utf.hpp"
#include <SDL.h>
#include <SDL_image.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_sdlrenderer2.h>
#include <implot.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <optional>
#include <set>
#include <spawn.h>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <unistd.h>

#ifndef TITAN_VERSION
#define TITAN_VERSION "0.2.0"
#endif
extern char** environ;
namespace titan::linux_monitor {
namespace {
namespace ui = dashboard::ui;
using dashboard::ReportProcess;
using dashboard::ReportPoint;
constexpr std::array pages{"Overview", "Processes", "Network", "Live timeline", "Kernel drivers", "Diagnostics", "Settings"};
bool finite(double value) { return std::isfinite(value); }
std::string reading(double value, const char* unit) {
    if (!finite(value)) return "Unavailable";
    char text[96]{}; std::snprintf(text, sizeof(text), "%.2f %s", value, unit); return text;
}
std::string lower(std::string text) { for (auto& ch : text) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A'; return text; }
std::filesystem::path home() { const auto* path = std::getenv("HOME"); return path ? path : "."; }
bool hardware_renderer_available() {
    std::error_code error;
    std::filesystem::directory_iterator device("/dev/dri", error), end;
    for (; !error && device != end; device.increment(error))
        if (device->path().filename().string().starts_with("renderD") && access(device->path().c_str(), R_OK | W_OK) == 0) return true;
    return false;
}
std::filesystem::path config_directory() { const auto* path = std::getenv("XDG_CONFIG_HOME"); return (path ? std::filesystem::path(path) : home() / ".config") / "titan-monitor"; }
std::filesystem::path documents() {
    std::ifstream input(config_directory().parent_path() / "user-dirs.dirs"); std::string line;
    while (std::getline(input, line)) if (line.starts_with("XDG_DOCUMENTS_DIR=")) {
        std::istringstream value(line.substr(18)); std::string path;
        if (value >> std::quoted(path)) {
            if (path.starts_with("$HOME")) path.replace(0, 5, home().string());
            if (std::filesystem::path(path).is_absolute()) return std::filesystem::path(path) / "TitanMonitorRecords";
        }
    }
    return home() / "Documents/TitanMonitorRecords";
}
const ReportPoint* point(const ReportProcess& app) { return app.points.empty() ? nullptr : &app.points.back(); }
struct Preferences {
    bool dark{true}; int density{1}; std::filesystem::path folder{documents()};
    void load(bool viewer) {
        std::ifstream input(config_directory() / (viewer ? "viewer.ini" : "workspace.ini"));
        if (!input && viewer) { input.clear(); input.open(config_directory() / "workspace.ini"); }
        std::string key, value;
        while (input >> key >> std::quoted(value)) {
            if (key == "folder") folder = value;
            else if (key == "dark") dark = value == "1";
            else if (key == "density" && (value == "0" || value == "1" || value == "2")) density = value[0] - '0';
        }
    }
    void save(bool viewer) const {
        std::error_code error; std::filesystem::create_directories(config_directory(), error);
        std::ofstream output(config_directory() / (viewer ? "viewer.ini" : "workspace.ini"));
        output << "dark " << dark << "\ndensity " << density << "\nfolder " << std::quoted(folder.string()) << '\n';
    }
};
class Desktop {
public:
    Desktop(bool viewer, std::string socket, std::filesystem::path report)
        : viewer_(viewer), socket_(std::move(socket)) {
        preferences_.load(viewer_);
        apply_theme();
        if (!report.empty()) open_report(report);
        else if (!viewer_) live();
    }
    void page(int value) { page_ = value; }
    void capture_options() { if (!viewer_) capture_requested_ = true; }
    bool ready() const {
        const auto data = feed_ ? feed_->snapshot() : nullptr;
        return data && data->error.empty() && data->report && data->report->samples.size() > 1;
    }
    void draw() {
        const auto data = feed_ ? feed_->snapshot() : nullptr;
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos); ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::Begin("Titan workspace", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        ui::brand_mark(40); ImGui::SameLine();
        ImGui::BeginGroup(); ui::display_text("T I T A N", 25); ImGui::TextColored(ui::colors().accent, viewer_ ? "REPORT VIEWER" : "MONITOR / LINUX"); ImGui::EndGroup();
        ImGui::SameLine(ImGui::GetWindowWidth() - 320);
        if (viewer_) ui::badge("View only", ui::Tone::info);
        else ui::badge(data && data->service ? "Collector connected" : "Local collector", data && data->service ? ui::Tone::success : ui::Tone::warning);
        ImGui::SameLine(); if (ImGui::Button(viewer_ ? "Open report..." : "Report Viewer...")) request_browser(false);
        ImGui::Separator();
        ImGui::BeginChild("Navigation", {205, -28}, ImGuiChildFlags_Borders);
        ImGui::Spacing(); ImGui::TextDisabled("OBSERVATORY"); ImGui::Spacing();
        for (int i = 0; i < 7; ++i) {
            if (i == 5) { ImGui::Spacing(); ImGui::Separator(); ImGui::TextDisabled("SYSTEM"); }
            if (ImGui::Selectable(pages[i], page_ == i, 0, {0, 36})) page_ = i;
        }
        ImGui::Spacing(); ImGui::Separator(); ImGui::TextDisabled("RESOURCES");
        for (int i = 0; i < 4; ++i) if (ImGui::Selectable(std::array{"CPU and threads", "Memory", "Storage and I/O", "Network interfaces"}[i])) { metric_ = i; page_ = 0; }
        ImGui::EndChild(); ImGui::SameLine();
        ImGui::BeginChild("Content", {0, -28});
        browser(); capture_dialog();
        if (viewer_) report_controls(data);
        else if (!recording_.empty()) {
            ImGui::TextWrapped("%s: %s", data && data->saved ? "Saved recording" : data && data->finished ? "Capture ended" : "Recording", recording_.c_str());
            if (data && !data->finished && ImGui::Button("Stop capture and save")) { stopping_ = true; feed_->stop(); }
            if (data && data->finished && ImGui::Button("Return to live monitoring")) live();
            ImGui::Separator();
        }
        if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
        if (data && !data->error.empty()) ImGui::TextWrapped("%s", data->error.c_str());
        if (page_ == 6) settings();
        else if (!data || !data->report) ui::empty_state(viewer_ ? "Open a report" : "Reading system data", viewer_ ?
            "Choose a .titan recording. Every workspace will show its recorded measurements." : "Connecting to TitanService and reading Linux kernel interfaces.", true);
        else if (page_ == 0) overview(*data);
        else if (page_ == 1) processes(*data);
        else if (page_ == 2) network(*data);
        else if (page_ == 3) events(*data);
        else if (page_ == 4) modules(*data);
        else diagnostics(*data);
        ImGui::EndChild();
        ImGui::Separator();
        ImGui::TextDisabled("%s  |  %llu events  |  %s", viewer_ ? "Report Viewer / view only" : "Linux / 1 s sampling",
            static_cast<unsigned long long>(data ? data->total : 0), data ? data->source.c_str() : "No source");
        ImGui::End();
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_O)) request_browser(false);
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_1)) page_ = 0;
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_2)) page_ = 1;
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_3)) page_ = 2;
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_4)) page_ = 3;
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_5)) page_ = 4;
    }
private:
    void apply_theme() { ui::apply_theme(1.f, preferences_.dark, static_cast<ui::Density>(preferences_.density)); }
    void live() { feed_ = std::make_unique<Monitor>(socket_); recording_.clear(); selected_process_.reset(); notice_.clear(); stopping_ = false; }
    void open_report(const std::filesystem::path& path) {
        report_ = path; through_ = INFINITY; offset_ = 0; range_ready_ = false;
        selected_process_.reset(); selected_event_.reset();
        feed_ = std::make_unique<Monitor>(report_, through_, offset_);
    }
    void request_browser(bool folder) {
        browser_requested_ = true; folder_browser_ = folder;
        browser_file_.clear();
        browser_directory_ = folder ? preferences_.folder : (!report_.empty() ? report_.parent_path() : preferences_.folder);
        std::error_code error;
        if (!std::filesystem::is_directory(browser_directory_, error)) browser_directory_ = home();
        std::snprintf(browser_path_.data(), browser_path_.size(), "%s", browser_directory_.c_str());
    }
    void browser() {
        if (std::exchange(browser_requested_, false)) ImGui::OpenPopup("Choose file or folder");
        ImGui::SetNextWindowSize({680, 460}, ImGuiCond_Appearing);
        if (!ImGui::BeginPopupModal("Choose file or folder", nullptr)) return;
        ImGui::TextUnformatted(folder_browser_ ? "Choose a recordings folder" : "Open a .titan report");
        if (ImGui::Button("Up")) { browser_directory_ = browser_directory_.parent_path(); std::snprintf(browser_path_.data(), browser_path_.size(), "%s", browser_directory_.c_str()); }
        ImGui::SameLine(); ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##directory", browser_path_.data(), browser_path_.size(), ImGuiInputTextFlags_EnterReturnsTrue)) browser_directory_ = browser_path_.data();
        ImGui::BeginChild("Files", {0, -72}, ImGuiChildFlags_Borders);
        std::error_code error;
        std::vector<std::filesystem::directory_entry> entries;
        for (const auto& entry : std::filesystem::directory_iterator(browser_directory_, std::filesystem::directory_options::skip_permission_denied, error)) entries.push_back(entry);
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.path().filename() < b.path().filename(); });
        for (const auto& entry : entries) {
            const bool directory = entry.is_directory(error);
            if (!directory && (folder_browser_ || (entry.path().extension() != ".titan" && !entry.path().string().ends_with(".titan.partial")))) continue;
            const auto label = (directory ? "[Folder] " : "") + entry.path().filename().string();
            if (ImGui::Selectable(label.c_str())) {
                if (directory) { browser_directory_ = entry.path(); std::snprintf(browser_path_.data(), browser_path_.size(), "%s", browser_directory_.c_str()); break; }
                browser_file_ = entry.path();
            }
        }
        ImGui::EndChild();
        if (!browser_file_.empty() && !folder_browser_) ImGui::TextWrapped("%s", browser_file_.filename().c_str());
        if (ImGui::Button(folder_browser_ ? "Use this folder" : "Open selected report")) {
            if (folder_browser_) { preferences_.folder = browser_directory_; preferences_.save(viewer_); ImGui::CloseCurrentPopup(); }
            else if (!browser_file_.empty()) {
                if (viewer_) open_report(browser_file_);
                else {
                    std::string executable = "TitanReportViewer", flag = "--open", file = browser_file_.string();
                    std::array<char*, 4> arguments{executable.data(), flag.data(), file.data(), nullptr}; pid_t child{};
                    const auto status = posix_spawnp(&child, executable.c_str(), nullptr, nullptr, arguments.data(), environ);
                    if (status) notice_ = std::string("Cannot open Report Viewer: ") + std::strerror(status);
                }
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine(); if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    void capture_dialog() {
        if (std::exchange(capture_requested_, false)) ImGui::OpenPopup("Start capture");
        ImGui::SetNextWindowSize({570, 0}, ImGuiCond_Appearing);
        if (!ImGui::BeginPopupModal("Start capture", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        ImGui::TextWrapped("Choose the Linux sources to record. Process identities are always included for attribution.");
        for (const auto& [label, bit] : std::array<std::pair<const char*, unsigned>, 7>{{
            {"CPU usage", 1}, {"Memory and working sets", 64}, {"Disk / process I/O", 4}, {"Thread snapshots", 2},
            {"TCP / UDP connections and interface rates", 16}, {"Loaded kernel modules", 256}, {"Full network packet bytes", 2048}}}) {
            bool enabled = categories_ & bit;
            if (ImGui::Checkbox(label, &enabled)) { if (enabled) categories_ |= bit; else categories_ &= ~bit; }
        }
        ImGui::TextWrapped("Save folder: %s", preferences_.folder.c_str());
        ImGui::TextWrapped("CPU, process and module data are polled every second. Short-lived activity between samples is not an event trace. Kernel module execution attribution is unavailable from procfs.");
        if (categories_ & 2048) ImGui::TextWrapped("Packet bytes require TitanService, CAP_NET_RAW and administrator-granted membership in the titan-monitor group. Packet drops and truncation are recorded. Encrypted traffic remains encrypted.");
        ImGui::BeginDisabled(viewer_ || !categories_);
        if (ImGui::Button("Start capture")) {
            try {
                if (!preferences_.folder.is_absolute()) throw std::runtime_error("Choose an absolute recordings folder in Settings");
                const auto now = std::time(nullptr); std::tm time{}; localtime_r(&now, &time);
                char filename[128]{}; std::strftime(filename, sizeof(filename), "Titan-%Y%m%d-%H%M%S", &time);
                recording_ = preferences_.folder / (std::string(filename) + "-" + std::to_string(monotonic_ns()) + ".titan");
                feed_ = std::make_unique<Monitor>(socket_, categories_, recording_); stopping_ = false; ImGui::CloseCurrentPopup();
            } catch (const std::exception& error) { notice_ = error.what(); }
        }
        ImGui::EndDisabled(); ImGui::SameLine(); if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    void reload() { selected_event_.reset(); feed_ = std::make_unique<Monitor>(report_, through_, offset_); }
    void report_controls(const std::shared_ptr<const ViewSnapshot>& data) {
        ui::badge("Report Viewer", ui::Tone::info); ImGui::SameLine(); ImGui::TextDisabled("View only / %s", report_.filename().c_str());
        if (data && data->finished) {
            if (!range_ready_) { minimum_ = data->first; maximum_ = cursor_ = data->last; range_ready_ = true; }
            ImGui::SetNextItemWidth(280);
            ImGui::BeginDisabled(maximum_ <= minimum_);
            ImGui::SliderScalar("Recorded time", ImGuiDataType_Double, &cursor_, &minimum_, &maximum_, "%.3f s");
            if (ImGui::IsItemDeactivatedAfterEdit()) { through_ = cursor_; offset_ = 0; reload(); }
            ImGui::SameLine(); if (ImGui::Button("Show entire report")) { through_ = INFINITY; cursor_ = maximum_; offset_ = 0; reload(); }
            ImGui::EndDisabled();
            if (page_ == 3) {
                ImGui::BeginDisabled(offset_ == 0); if (ImGui::SmallButton("First events")) { offset_ = 0; reload(); } ImGui::EndDisabled();
                ImGui::SameLine(); ImGui::BeginDisabled(offset_ + data->rows.size() >= data->total);
                if (ImGui::SmallButton("Next events")) { offset_ += data->rows.size(); reload(); } ImGui::EndDisabled();
                ImGui::SameLine(); ImGui::TextDisabled("%llu-%llu / %llu", static_cast<unsigned long long>(offset_ + 1),
                    static_cast<unsigned long long>(offset_ + data->rows.size()), static_cast<unsigned long long>(data->total));
            }
        } else ImGui::TextDisabled("Reading recorded data...");
        ImGui::Separator();
    }
    void chart(const ViewSnapshot& data, int metric, const ReportProcess* process = nullptr) {
        std::vector<double> time, first, second;
        double peak = metric == 0 ? 100. : 1.;
        if (process) for (const auto& sample : process->points) {
            time.push_back(sample.seconds - process->points.back().seconds);
            first.push_back(metric == 0 ? sample.cpu : metric == 1 ? sample.memory : metric == 2 ? sample.disk_read : sample.rx);
            second.push_back(metric == 2 ? sample.disk_write : metric == 3 ? sample.tx : dashboard::report_missing);
        } else if (data.report) for (const auto& sample : data.report->samples) {
            time.push_back(sample.seconds - data.report->samples.back().seconds);
            first.push_back(sample.metrics[metric][0]);
            second.push_back(metric == 0 && sample.ram_total > 0 ? 100. * sample.metrics[1][0] / sample.ram_total : sample.metrics[metric][1]);
        }
        for (auto value : first) if (finite(value)) peak = std::max(peak, value * 1.1);
        for (auto value : second) if (finite(value)) peak = std::max(peak, value * 1.1);
        if (ImPlot::BeginPlot("##resource-history", {-1, 260}, ImPlotFlags_NoMenus)) {
            ImPlot::SetupAxes(nullptr, metric == 0 ? "Percent" : metric == 1 ? (process ? "MiB" : "GiB") : metric == 2 ? "MiB/s" : (process ? "KiB/s" : "Mbps"), ImPlotAxisFlags_Lock, ImPlotAxisFlags_Lock);
            ImPlot::SetupAxesLimits(-60, 0, 0, peak, ImPlotCond_Always);
            if (!time.empty()) {
                ImPlot::SetNextLineStyle(ui::colors().series[0], 2);
                ImPlot::PlotLine(metric == 0 ? "CPU" : metric < 2 ? "Memory" : metric == 2 ? "Read" : "Receive", time.data(), first.data(), time.size());
                if (metric >= 2 || (!process && metric == 0)) {
                    ImPlot::SetNextLineStyle(ui::colors().series[1], 2);
                    ImPlot::PlotLine(metric == 0 ? "Memory used (%)" : metric == 2 ? "Write" : "Send", time.data(), second.data(), time.size());
                }
            }
            ImPlot::EndPlot();
        }
    }
    void overview(const ViewSnapshot& data) {
        ui::page_heading("Overview", viewer_ ? "Recorded system resources / view only" : "System resources / Linux kernel counters");
        if (!viewer_) { ImGui::BeginDisabled(!recording_.empty() && !data.finished); if (ImGui::Button("Start capture...")) capture_requested_ = true; ImGui::EndDisabled(); }
        if (data.report->samples.empty()) { ui::empty_state("Measurements unavailable", "This recording contains no dashboard measurements."); return; }
        const auto& latest = data.report->samples.back();
        if (ImGui::BeginTable("ResourceCards", 4, ImGuiTableFlags_SizingStretchSame)) {
            for (int i = 0; i < 4; ++i) {
                ImGui::TableNextColumn(); ImGui::PushID(i);
                ImGui::BeginChild("Card", {0, 145}, ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                if (ImGui::Selectable(std::array{"Processor", "Memory", "Disk", "Network"}[i], metric_ == i)) metric_ = i;
                const auto value = latest.metrics[i][0] + (i >= 2 ? latest.metrics[i][1] : 0.);
                ui::display_text(reading(value, std::array{"%", "GiB", "MiB/s", "Mbps"}[i]).c_str(), 26);
                if (i == 0) ImGui::TextDisabled("%u logical processors", latest.cores);
                if (i == 1) {
                    if (finite(latest.ram_total)) ImGui::TextDisabled("of %.2f GiB physical", latest.ram_total);
                    else ImGui::TextDisabled("Physical memory unavailable");
                }
                if (i == 2) ImGui::TextDisabled("Whole devices / excludes partitions");
                if (i == 3) ImGui::TextDisabled("Interface octets / includes loopback");
                ImGui::EndChild(); ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Spacing(); ui::section_heading(std::array{"CPU & memory activity", "Memory history", "Disk read / write", "Network receive / send"}[metric_]);
        chart(data, metric_);
        ui::section_heading("Top processes");
        auto apps = sorted_processes(data, 0);
        std::erase_if(apps, [](const auto* app) { return app->ended; });
        if (ImGui::BeginTable("TopProcesses", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn("Process"); ImGui::TableSetupColumn("PID"); ImGui::TableSetupColumn("CPU"); ImGui::TableSetupColumn("Memory"); ImGui::TableHeadersRow();
            for (std::size_t i = 0; i < std::min<std::size_t>(apps.size(), 8); ++i) {
                const auto& app = *apps[i]; const auto* value = point(app);
                ImGui::TableNextRow(); ImGui::TableNextColumn();
                const auto label = app.name + "##" + std::to_string(app.pid) + '-' + std::to_string(app.creation);
                if (ImGui::Selectable(label.c_str())) { selected_process_ = std::pair{app.pid, app.creation}; page_ = 1; }
                ImGui::TableNextColumn(); ImGui::Text("%u", app.pid); ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(value ? value->cpu : NAN, "%").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(value ? value->memory : NAN, "MiB").c_str());
            }
            ImGui::EndTable();
        }
    }
    std::vector<const ReportProcess*> sorted_processes(const ViewSnapshot& data, int column) {
        std::vector<const ReportProcess*> result;
        const auto term = lower(search_.data());
        for (const auto& process : data.report->processes) {
            if (!term.empty() && lower(process.name + ' ' + std::to_string(process.pid)).find(term) == std::string::npos) continue;
            result.push_back(&process);
        }
        std::stable_sort(result.begin(), result.end(), [column](const auto* a, const auto* b) {
            const auto* left = point(*a); const auto* right = point(*b);
            const auto x = left ? (column == 1 ? left->memory : left->cpu) : NAN;
            const auto y = right ? (column == 1 ? right->memory : right->cpu) : NAN;
            if (finite(x) != finite(y)) return finite(x);
            return finite(x) && x != y ? x > y : a->pid < b->pid;
        });
        return result;
    }
    void processes(const ViewSnapshot& data) {
        if (selected_process_) {
            const auto found = std::find_if(data.report->processes.begin(), data.report->processes.end(), [&](const auto& app) { return *selected_process_ == std::pair{app.pid, app.creation}; });
            if (found != data.report->processes.end()) { process_details(data, *found); return; }
            selected_process_.reset();
        }
        ui::page_heading("Processes", viewer_ ? "Recorded process instances / last observed readings" : "Observed process instances / CPU share of total system capacity");
        ImGui::SetNextItemWidth(320); ImGui::InputTextWithHint("##process-filter", "Search application or PID", search_.data(), search_.size());
        ImGui::SameLine(); ImGui::Checkbox("Rank by memory", &memory_sort_);
        const auto apps = sorted_processes(data, memory_sort_ ? 1 : 0);
        if (ImGui::BeginTable("Processes", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable, {0, -1})) {
            for (const auto* name : {"Application", "PID", "CPU", "Memory", "Threads", "Read", "Write"}) ImGui::TableSetupColumn(name);
            ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
            ImGuiListClipper clipper; clipper.Begin(apps.size());
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& app = *apps[i]; const auto* value = point(app);
                ImGui::TableNextRow(); ImGui::TableNextColumn();
                const auto label = app.name + (app.ended ? " (exited)" : "") + "##" + std::to_string(app.pid) + '-' + std::to_string(app.creation);
                if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) selected_process_ = std::pair{app.pid, app.creation};
                ImGui::TableNextColumn(); ImGui::Text("%u", app.pid); ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(value ? value->cpu : NAN, "%").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(value ? value->memory : NAN, "MiB").c_str());
                ImGui::TableNextColumn(); ImGui::Text("%u", app.threads);
                ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(value ? value->disk_read : NAN, "MiB/s").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(value ? value->disk_write : NAN, "MiB/s").c_str());
            }
            ImGui::EndTable();
        }
    }
    void process_details(const ViewSnapshot& data, const ReportProcess& app) {
        ui::page_heading(app.name.c_str(), app.path.c_str()); ImGui::Text("PID %u / instance %llu", app.pid, static_cast<unsigned long long>(app.creation));
        if (app.ended) ui::badge("Exited / last observed values", ui::Tone::info);
        if (ImGui::Button("Back to processes")) { selected_process_.reset(); return; }
        const auto* value = point(app);
        ImGui::Text("CPU %s / Memory %s", reading(value ? value->cpu : NAN, "%").c_str(), reading(value ? value->memory : NAN, "MiB").c_str());
        int metric = detail_metric_; ImGui::Combo("History", &metric, "CPU\0Memory\0Disk read/write\0Network\0"); detail_metric_ = metric;
        chart(data, metric, &app);
        ui::section_heading("Threads", "Observed snapshots / unavailable CPU or cycle measurements remain gaps");
        if (ImGui::BeginTable("Threads", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, {0, -1})) {
            for (const auto* label : {"TID", "Name", "CPU", "Kernel time", "User time"}) ImGui::TableSetupColumn(label);
            ImGui::TableHeadersRow();
            for (const auto& [id, thread] : app.thread_details) {
                ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::Text("%u", id); ImGui::TableNextColumn(); ImGui::TextUnformatted(thread.name.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(thread.cpu, "%").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(thread.creation ? thread.kernel / 10000. : NAN, "ms").c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(thread.creation ? thread.user / 10000. : NAN, "ms").c_str());
            }
            ImGui::EndTable();
        }
    }
    void network(const ViewSnapshot& data) {
        ui::page_heading("Network", "TCP/UDP socket inventory / interface totals are shown on Overview");
        ImGui::TextWrapped("Socket queues are not throughput counters. Per-process network throughput is unavailable from this source. Packet bytes are logged only when selected in Start capture.");
        ImGui::Text("Observed raw packets: %llu", static_cast<unsigned long long>(data.packets));
        if (ImGui::Button("Inspect packet records")) { page_ = 3; packet_filter_ = true; }
        if (ImGui::BeginTable("Connections", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY, {0, -1})) {
            ImGui::TableSetupColumn("Process / PID"); ImGui::TableSetupColumn("Protocol / local -> remote"); ImGui::TableSetupColumn("Socket state"); ImGui::TableHeadersRow();
            for (const auto& [inode, event] : data.endpoints) {
                ImGui::TableNextRow(); ImGui::TableNextColumn();
                if (event.pid == unknown_id) ImGui::TextDisabled("Owner unavailable");
                else {
                    const auto app = std::find_if(data.report->processes.rbegin(), data.report->processes.rend(), [&](const auto& app) { return app.pid == event.pid; });
                    if (app == data.report->processes.rend()) ImGui::Text("PID %u", event.pid);
                    else ImGui::Text("%s (%u)", app->name.c_str(), event.pid);
                }
                ImGui::TableNextColumn(); ImGui::TextUnformatted(event.name.c_str()); ImGui::TableNextColumn();
                const auto* state = event.source_flags == 1 ? "Established" : event.source_flags == 2 ? "SYN sent" :
                    event.source_flags == 3 ? "SYN received" : event.source_flags == 4 ? "FIN wait 1" :
                    event.source_flags == 5 ? "FIN wait 2" : event.source_flags == 6 ? "Time wait" :
                    event.source_flags == 7 ? (event.name.starts_with("UDP") ? "Unconnected" : "Closed") :
                    event.source_flags == 8 ? "Close wait" : event.source_flags == 9 ? "Last ACK" :
                    event.source_flags == 10 ? "Listening" : event.source_flags == 11 ? "Closing" : "Unknown";
                ImGui::TextUnformatted(state);
            }
            ImGui::EndTable();
        }
    }
    void events(const ViewSnapshot& data) {
        ui::page_heading(viewer_ ? "Recorded timeline" : "Live timeline", "Timestamped source records / select to inspect details");
        ImGui::Checkbox("Packet records only", &packet_filter_);
        const float list_height = std::max(130.f, ImGui::GetContentRegionAvail().y * .55f);
        if (ImGui::BeginTable("Events", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable, {0, list_height})) {
            for (const auto* label : {"Seconds", "Type", "PID", "Detail"}) ImGui::TableSetupColumn(label);
            ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
            std::vector<const Event*> rows; for (const auto& event : data.rows) if (!packet_filter_ || event.id == packet_id) rows.push_back(&event);
            ImGuiListClipper clipper; clipper.Begin(rows.size());
            while (clipper.Step()) for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                const auto& event = *rows[index]; ImGui::PushID(index);
                ImGui::TableNextRow(); ImGui::TableNextColumn();
                char label[64]{}; std::snprintf(label, sizeof(label), "%.6f", event.seconds);
                if (ImGui::Selectable(label, false, ImGuiSelectableFlags_SpanAllColumns)) { selected_event_ = event; packet_offset_ = 0; }
                ImGui::TableNextColumn(); ImGui::TextUnformatted(event.id == packet_id ? "Raw packet" : kind_name(event.kind));
                ImGui::TableNextColumn(); if (event.pid == unknown_id) ImGui::TextDisabled("Unknown"); else ImGui::Text("%u", event.pid);
                ImGui::TableNextColumn(); if (event.id == packet_id) ImGui::Text("%zu captured / %llu wire bytes", event.name.size(), static_cast<unsigned long long>(event.value));
                else ImGui::TextUnformatted(event.name.c_str());
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("%zu displayed / %llu delivered. Reports expose earlier events through paging.", data.rows.size(), static_cast<unsigned long long>(data.total));
        if (!selected_event_) return;
        const auto& event = *selected_event_;
        ImGui::BeginChild("Event details", {0, 0}, ImGuiChildFlags_Borders);
        ImGui::Text("%s / %.9f s", kind_name(event.kind), event.seconds);
        if (dashboard::is_dashboard_record(event)) {
            for (const auto& [label, value] : dashboard::report_event_fields(event)) ImGui::TextWrapped("%s: %s", label.c_str(), value.c_str());
        } else if (event.id == packet_id) {
            ImGui::Text("Interface %u / packet type %u / %s", event.peer, event.opcode, event.source_flags & 1 ? "truncated" : "complete observation");
            if (ImGui::Button("Previous bytes") && packet_offset_ >= 1024) packet_offset_ -= 1024;
            ImGui::SameLine(); if (ImGui::Button("Next bytes") && packet_offset_ + 1024 < event.name.size()) packet_offset_ += 1024;
            for (std::size_t offset = packet_offset_; offset < std::min(event.name.size(), packet_offset_ + 1024); offset += 16) {
                std::ostringstream bytes; bytes << std::hex << std::setw(6) << std::setfill('0') << offset << "  ";
                for (std::size_t i = offset; i < std::min(event.name.size(), offset + 16); ++i) bytes << std::setw(2) << unsigned(static_cast<unsigned char>(event.name[i])) << ' ';
                ImGui::TextUnformatted(bytes.str().c_str());
            }
        } else { ImGui::TextWrapped("%s", event.name.c_str()); if (event.has_value) ImGui::Text("Value: %llu", static_cast<unsigned long long>(event.value)); }
        if (ImGui::CollapsingHeader("Source record")) {
            ImGui::Text("Raw timestamp: %lld / related: %lld", static_cast<long long>(event.raw), static_cast<long long>(event.related_raw));
            ImGui::Text("PID: %u / TID: %u / CPU: %u / peer: %u", event.pid, event.tid, event.cpu, event.peer);
            ImGui::TextDisabled("4294967295 denotes an unavailable identifier");
            ImGui::Text("Event ID: %u / opcode: %u / version: %u", event.id, event.opcode, event.version);
            ImGui::Text("Sequence: %llu / flags: 0x%08x / status: %d", static_cast<unsigned long long>(event.source_sequence), event.source_flags, event.source_status);
            const auto& guid = event.provider;
            ImGui::Text("Provider: %08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", guid.Data1, guid.Data2, guid.Data3,
                guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
            ImGui::Text("Address: 0x%016llx / value present: %s / rundown: %s", static_cast<unsigned long long>(event.address),
                event.has_value ? "yes" : "no", event.rundown ? "yes" : "no");
            if (event.has_duration) ImGui::Text("Duration: %.9f s", event.duration_seconds);
            if (!event.attributed_module.empty()) ImGui::TextWrapped("Attributed module: %s / RVA: 0x%x", event.attributed_module.c_str(), event.attributed_module_rva);
            for (std::size_t i = 0; i < event.frames.size(); ++i)
                ImGui::Text("Frame / raw data [%zu]: 0x%016llx", i, static_cast<unsigned long long>(event.frames[i]));
        }
        ImGui::EndChild();
    }
    void modules(const ViewSnapshot& data) {
        ui::page_heading("Kernel drivers", "Loaded Linux modules / observed inventory");
        ImGui::TextWrapped("Linux already exposes this inventory through /proc/modules. No additional Titan kernel driver is needed. Module CPU attribution, IRQ duration and function tracing are not supplied by this polling source.");
        if (ImGui::BeginTable("Modules", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable, {0, -1})) {
            ImGui::TableSetupColumn("Module / state / dependencies"); ImGui::TableSetupColumn("Size"); ImGui::TableSetupColumn("References"); ImGui::TableHeadersRow();
            for (const auto& [name, event] : data.modules) {
                ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::TextUnformatted(name.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(reading(event.value / 1024., "KiB").c_str());
                ImGui::TableNextColumn(); ImGui::Text("%u", event.peer);
            }
            ImGui::EndTable();
        }
    }
    void diagnostics(const ViewSnapshot& data) {
        ui::page_heading("Collection diagnostics", "Source availability, scope, clocks and delivery integrity");
        ImGui::TextWrapped("Source: %s", data.source.c_str());
        ImGui::Text("Delivered: %llu / retained: %zu", static_cast<unsigned long long>(data.total), data.rows.size());
        ImGui::Text("Clock frequency: %lld Hz", static_cast<long long>(data.trace.clock_frequency));
        ImGui::Text("Observed collector drops: %llu", static_cast<unsigned long long>(data.trace.events_lost));
        ImGui::Text("Raw packet observations: %llu", static_cast<unsigned long long>(data.packets));
        ImGui::TextWrapped("The service reads existing Linux interfaces. Unprivileged clients receive their own process details; root and administrator-authorized titan-monitor group members can observe the whole system and request raw packets. No process-control or arbitrary-file-write operation is exposed by the service.");
        ImGui::TextWrapped("Polling can miss processes or threads that begin and end between samples. These are resource measurements and inventories, not a complete syscall or scheduler trace.");
        if (!data.service && !viewer_) ImGui::TextWrapped("Service unavailable. Check: systemctl status titan-monitor.service. Local readings continue with the desktop user's permissions.");
        if (!data.recording.empty()) ImGui::TextWrapped("Recording: %s", data.recording.c_str());
    }
    void settings() {
        ui::page_heading("Workspace settings", "Appearance, density and recording location");
        if (ImGui::Checkbox("Dark appearance", &preferences_.dark)) { apply_theme(); preferences_.save(viewer_); }
        if (ImGui::Combo("Information density", &preferences_.density, "Comfortable\0Compact\0Expert\0")) { apply_theme(); preferences_.save(viewer_); }
        ImGui::SeparatorText("Capture recordings");
        ImGui::TextWrapped("%s", preferences_.folder.c_str());
        ImGui::BeginDisabled(viewer_); if (ImGui::Button("Choose recordings folder...")) request_browser(true);
        ImGui::SameLine(); if (ImGui::Button("Use Documents default")) { preferences_.folder = documents(); preferences_.save(viewer_); } ImGui::EndDisabled();
        ImGui::SeparatorText("Keyboard"); ImGui::TextUnformatted("Ctrl+O  Open report\nCtrl+1-5  Switch workspace\nTab / Shift+Tab  Move focus\nEnter / Space  Activate control");
        ImGui::SeparatorText("Linux components"); ImGui::Text("Desktop and service version: %s", TITAN_VERSION);
        ImGui::TextWrapped("The Debian package includes this desktop, Report Viewer, the archive CLI and titan-monitor.service. Existing Linux kernel interfaces provide collection; there is no separate DKMS driver to install.");
    }
    bool viewer_{}, stopping_{}, capture_requested_{}, browser_requested_{}, folder_browser_{}, range_ready_{}, memory_sort_{}, packet_filter_{};
    std::string socket_, notice_;
    std::filesystem::path report_, recording_, browser_directory_, browser_file_;
    Preferences preferences_;
    std::unique_ptr<Monitor> feed_;
    std::array<char, 256> search_{};
    std::array<char, 4096> browser_path_{};
    std::optional<std::pair<unsigned, std::uint64_t>> selected_process_;
    std::optional<Event> selected_event_;
    unsigned categories_{default_categories}; int page_{}, metric_{}, detail_metric_{};
    double minimum_{}, maximum_{}, cursor_{}, through_{INFINITY}; std::uint64_t offset_{}; std::size_t packet_offset_{};
};
}
}

int main(int argc, char** argv) {
    using namespace titan::linux_monitor;
    bool viewer = std::filesystem::path(argv[0]).filename() == "TitanReportViewer", check_source{};
    std::filesystem::path report, screenshot;
    std::string socket = "/run/titan-monitor/collector.sock";
    unsigned smoke{}, page{}; bool show_capture{};
    for (int i = 1; i < argc; ++i) if (std::string_view(argv[i]) == "--report-viewer" || std::string_view(argv[i]) == "--open") viewer = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view option(argv[i]);
        if (option == "--version") { std::printf("Titan Monitor Linux desktop %s\n", TITAN_VERSION); return 0; }
        if (option == "--help") { std::puts("TitanDashboard [--open FILE.titan] [--socket PATH]\nTitanReportViewer --open FILE.titan\nLinux desktop, live monitoring and view-only reports."); return 0; }
        if (option == "--open" && i + 1 < argc) report = argv[++i];
        else if (option == "--socket" && i + 1 < argc) socket = argv[++i];
        else if (option == "--smoke-ms" && i + 1 < argc) smoke = std::min(120000u, static_cast<unsigned>(std::stoul(argv[++i])));
        else if (option == "--screenshot" && i + 1 < argc) screenshot = argv[++i];
        else if (option == "--report-viewer") {}
        else if (option == "--activity") page = 1;
        else if (option == "--network-activity") page = 2;
        else if (option == "--trace-overview") page = 3;
        else if (option == "--drivers") page = 4;
        else if (option == "--diagnostics") page = 5;
        else if (option == "--settings") page = 6;
        else if (option == "--check-source") check_source = true;
        else if (option == "--capture-options" && !viewer) show_capture = true;
        else { std::fprintf(stderr, "Unsupported desktop option: %s\n", argv[i]); return 2; }
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER)) { std::fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    const auto* selected_renderer = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
    const bool software_renderer = selected_renderer ? std::strcmp(selected_renderer, "software") == 0 : !hardware_renderer_available();
    if (software_renderer) SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
    SDL_Window* window = SDL_CreateWindow(viewer ? "TITAN Monitor - Report Viewer" : "TITAN Monitor", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        1280, 850, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, -1,
        software_renderer ? SDL_RENDERER_SOFTWARE : SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : nullptr;
    if (window && !renderer) {
        SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!window || !renderer) { std::fprintf(stderr, "Cannot create desktop: %s\n", SDL_GetError()); SDL_Quit(); return 1; }
    IMGUI_CHECKVERSION(); ImGui::CreateContext(); ImPlot::CreateContext();
    auto& io = ImGui::GetIO(); io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
    std::error_code error; std::filesystem::create_directories(config_directory(), error);
    const auto layout = (config_directory() / (viewer ? "viewer-layout.ini" : "layout.ini")).string(); io.IniFilename = smoke ? nullptr : layout.c_str();
    auto* normal = io.Fonts->AddFontFromFileTTF("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 15);
    auto* mono = io.Fonts->AddFontFromFileTTF("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", 14);
    titan::dashboard::ui::set_fonts(normal, mono);
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer); ImGui_ImplSDLRenderer2_Init(renderer);
    SDL_Texture* logo = IMG_LoadTexture(renderer, "/usr/share/pixmaps/titan-monitor.png");
#ifdef TITAN_LOGO_SOURCE
    if (!logo) logo = IMG_LoadTexture(renderer, TITAN_LOGO_SOURCE);
#endif
    if (logo) { int width{}, height{}; SDL_QueryTexture(logo, nullptr, nullptr, &width, &height);
        titan::dashboard::ui::set_brand_texture(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(logo)), {float(width), float(height)}); }
    int status{};
    try {
        Desktop desktop(viewer, socket, report); desktop.page(page); if (show_capture) desktop.capture_options();
        const auto started = std::chrono::steady_clock::now(); bool done{};
        while (!done) {
            SDL_Event event;
            while (SDL_PollEvent(&event)) { ImGui_ImplSDL2_ProcessEvent(&event);
                if (event.type == SDL_QUIT || (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE)) done = true; }
            ImGui_ImplSDLRenderer2_NewFrame(); ImGui_ImplSDL2_NewFrame(); ImGui::NewFrame(); desktop.draw(); ImGui::Render();
            SDL_SetRenderDrawColor(renderer, 3, 10, 21, 255); SDL_RenderClear(renderer); ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
            if (!screenshot.empty() && elapsed >= 1800) {
                int width{}, height{}; SDL_GetRendererOutputSize(renderer, &width, &height);
                auto* surface = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
                if (!surface || SDL_RenderReadPixels(renderer, nullptr, surface->format->format, surface->pixels, surface->pitch) || IMG_SavePNG(surface, screenshot.c_str())) status = 3;
                if (surface) SDL_FreeSurface(surface); screenshot.clear();
            }
            SDL_RenderPresent(renderer); SDL_Delay(16);
            if (smoke && elapsed >= smoke) done = true;
        }
        if (check_source && !desktop.ready()) status = 4;
    } catch (const std::exception& failure) { std::fprintf(stderr, "Titan desktop: %s\n", failure.what()); status = 1; }
    titan::dashboard::ui::set_brand_texture(0, {}); if (logo) SDL_DestroyTexture(logo);
    ImGui_ImplSDLRenderer2_Shutdown(); ImGui_ImplSDL2_Shutdown(); ImPlot::DestroyContext(); ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer); SDL_DestroyWindow(window); SDL_Quit(); return status;
}
