#include "Native.hpp"
#include "Performance.hpp"
#include "NetworkActivity.hpp"
#include "TraceOverview.hpp"
#include "Session.hpp"
#include "DriverDetails.hpp"
#include "ExecutionActions.hpp"
#include "PacketInspector.hpp"
#include "ProcessActions.hpp"

#include "Shared/Utf.hpp"

#include <objbase.h>
#include <shellapi.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <implot.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string_view>
#include <utility>

namespace titan::dashboard {
namespace {

constexpr const char* capture_window = "Capture and filters";
constexpr const char* timeline_window = "Trace timeline";
constexpr const char* events_window = "Event stream";
constexpr const char* detail_window = "Event details";
constexpr const char* health_window = "Trace integrity";
constexpr ImVec4 accent{0.13f, 0.49f, 0.57f, 1.0f};
constexpr ImVec4 attention{0.72f, 0.35f, 0.16f, 1.0f};
constexpr std::array<ImVec4, track_count> track_colors{{
    {0.39f, 0.77f, 0.72f, 1}, {0.52f, 0.70f, 0.97f, 1}, {0.68f, 0.56f, 0.89f, 1},
    {0.97f, 0.68f, 0.43f, 1}, {0.87f, 0.71f, 0.45f, 1}, {0.36f, 0.70f, 0.91f, 1},
    {0.52f, 0.78f, 0.54f, 1}, {0.94f, 0.56f, 0.57f, 1}, {0.62f, 0.68f, 0.78f, 1},
    attention, {0.61f, 0.68f, 0.78f, 1}
}};
constexpr auto session_limit = 6U;

struct Bounds {
    double before;
    double after;
};

struct Points {
    std::vector<double> times;
    std::vector<double> values;
};

struct View {
    View(std::uint32_t key, std::string label, TraceOptions options, std::wstring archive)
        : key(key), label(std::move(label)), offline(!options.input.empty() || !archive.empty()),
          network_source(!offline && options.system && options.mode != TraceOptions::Mode::lightweight),
          recording(utf8(options.recording)), local_driver_trace(!offline && !options.service_feed),
          session(std::move(options), std::move(archive)) {
        tracks.fill(true);
    }

    void sync() {
        if (frozen) {
            return;
        }
        auto current = session.snapshot();
        if (current == data) {
            return;
        }
        rows.clear();
        dirty = true;
        data = std::move(current);
        for (auto& series : points) {
            series.times.clear();
            series.values.clear();
        }
        for (const auto& bucket : data->buckets) {
            for (std::size_t track = 0; track < track_count; ++track) {
                if (bucket.counts[track] != 0) {
                    points[track].times.push_back(bucket.midpoint);
                    points[track].values.push_back(static_cast<double>(bucket.counts[track]));
                }
            }
        }
        cpu_lanes.clear();
        thread_lanes.clear();
        gaps.clear();
        stacks.clear();
        for (const auto& row : data->rows) {
            if (const auto& interval = row.observation.running; interval && interval->end > interval->begin) {
                cpu_lanes[interval->cpu].push_back(&row);
                thread_lanes[{interval->thread.id, interval->thread.start}].push_back(&row);
            }
            if (row.observation.gap && std::isfinite(row.event.seconds)) {
                gaps.push_back(row.event.seconds);
            }
            if (row.event.kind == Kind::stack && !row.event.frames.empty() && row.event.tid != unknown_id) {
                const auto [it, unique] = stacks.try_emplace({row.event.related_raw, row.event.tid}, &row);
                if (!unique) {
                    it->second = nullptr;
                }
            }
        }
        if (fit) {
            fit_range();
        }
    }

    void fit_range() {
        fit = true;
        if (!data || data->buckets.empty()) {
            minimum = 0;
            maximum = 1;
            return;
        }
        minimum = data->buckets.front().midpoint - data->bucket_width / 2.0;
        maximum = data->buckets.back().midpoint + data->bucket_width / 2.0;
    }

    void filter();

    std::uint32_t key;
    std::string label;
    bool offline;
    bool network_source;
    std::string recording;
    bool local_driver_trace{};
    Session session;
    std::shared_ptr<const Snapshot> data;
    std::array<Points, track_count> points;
    std::map<std::uint32_t, std::vector<const Row*>> cpu_lanes;
    std::map<std::pair<std::uint32_t, std::int64_t>, std::vector<const Row*>> thread_lanes;
    std::vector<double> gaps;
    std::map<std::pair<std::int64_t, std::uint32_t>, const Row*> stacks;
    std::array<bool, track_count> tracks{};
    std::array<char, 128> search{};
    std::array<char, 16> pid{};
    std::vector<const Row*> rows;
    std::optional<Row> selected;
    std::optional<Bounds> range;
    std::optional<double> cursor;
    std::optional<Track> selecting;
    double start_selection{};
    double minimum{};
    double maximum{1};
    bool fit{true};
    bool frozen{};
    bool range_only{};
    bool dirty{true};
    bool stop_requested{};
    bool by_thread{};
    bool show_execution{true};
    int first_lane{};
};

std::string id_text(std::uint32_t id) {
    return id == unknown_id ? "-" : std::to_string(id);
}

char lower_ascii(char character) {
    return character >= 'A' && character <= 'Z' ? static_cast<char>(character + 'a' - 'A') : character;
}

bool matches(std::string_view input, std::string_view term) {
    if (term.empty()) {
        return true;
    }
    return std::search(input.begin(), input.end(), term.begin(), term.end(), [](char a, char b) {
        return lower_ascii(a) == lower_ascii(b);
    }) != input.end();
}

void View::filter() {
    if (!dirty) {
        return;
    }
    dirty = false;
    rows.clear();
    if (!data) {
        return;
    }
    std::uint32_t wanted_pid = unknown_id;
    const std::string_view pid_text(pid.data());
    if (!pid_text.empty()) {
        const auto result = std::from_chars(pid_text.data(), pid_text.data() + pid_text.size(), wanted_pid);
        if (result.ec != std::errc{} || result.ptr != pid_text.data() + pid_text.size()) {
            return;
        }
    }
    const std::string_view term(search.data());
    rows.reserve(data->rows.size());
    for (const auto& row : data->rows) {
        const auto& event = row.event;
        if (tracks[static_cast<std::size_t>(track_for(event.kind))] &&
            (pid_text.empty() || event.pid == wanted_pid) &&
            (!range_only || !range || (event.seconds >= range->before && event.seconds <= range->after)) &&
            (matches(kind_name(event.kind), term) || matches(event.name, term))) {
            rows.push_back(&row);
        }
    }
}

std::string guid_text(const GUID& guid) {
    wchar_t result[40]{};
    return StringFromGUID2(guid, result, ARRAYSIZE(result)) ? utf8(result) : std::string{};
}

void csv_text(std::ostream& output, std::string_view value) {
    output << '"';
    if (!value.empty() && std::string_view("=+-@\t\r").find(value.front()) != std::string_view::npos) {
        output << '\'';
    }
    for (const auto c : value) {
        if (c == '"') {
            output << '"';
        }
        output << c;
    }
    output << '"';
}

bool write_csv(std::wstring_view path, const std::vector<const Row*>& rows) {
    std::ofstream output(std::filesystem::path(path), std::ios::binary);
    output.imbue(std::locale::classic());
    output << "row,seconds,raw_timestamp,kind,pid,tid,cpu,peer_id,provider,activity,opcode,"
              "event_id,version,value,address,duration_seconds,rundown,detail_truncated,name,"
              "running_start_seconds,running_end_seconds,running_tid,running_pid,ready_seconds,sample_module\r\n";
    output << std::setprecision(17);
    for (const auto* row : rows) {
        const auto& e = row->event;
        output << row->id << ',' << e.seconds << ',' << e.raw << ',';
        csv_text(output, kind_name(e.kind));
        output << ',' << (e.pid == unknown_id ? "" : std::to_string(e.pid))
               << ',' << (e.tid == unknown_id ? "" : std::to_string(e.tid))
               << ',' << (e.cpu == unknown_id ? "" : std::to_string(e.cpu))
               << ',' << (e.peer == unknown_id ? "" : std::to_string(e.peer)) << ',';
        csv_text(output, guid_text(e.provider));
        output << ',';
        csv_text(output, guid_text(e.activity));
        output << ',' << static_cast<unsigned>(e.opcode) << ',' << e.id << ','
               << static_cast<unsigned>(e.version) << ',';
        if (e.has_value) {
            output << e.value;
        }
        output << ',';
        if (e.address) {
            output << e.address;
        }
        output << ',';
        if (e.has_duration) {
            output << e.duration_seconds;
        }
        output << ',' << e.rundown << ',' << row->detail_truncated << ',';
        csv_text(output, e.name);
        if (const auto& running = row->observation.running) {
            output << ',' << running->begin << ',' << running->end << ','
                   << (running->thread.id == unknown_id ? "" : std::to_string(running->thread.id)) << ','
                   << (running->process.id == unknown_id ? "" : std::to_string(running->process.id));
        } else {
            output << ",,,,";
        }
        output << ',';
        if (row->observation.ready_seconds) {
            output << *row->observation.ready_seconds;
        }
        output << ',';
        csv_text(output, row->observation.module);
        output << "\r\n";
    }
    output.close();
    return output.good();
}

const char* status_text(const View& view) {
    const auto& data = *view.data;
    if (!data.finished) {
        if (view.stop_requested) {
            return "Stopping";
        }
        return view.offline ? "Reading ETL" : "Capturing";
    }
    if (data.status != ERROR_SUCCESS && data.status != ERROR_CANCELLED) {
        return "Capture failed";
    }
    return data.cancelled ? "Stopped" : view.offline ? "Opened" : "Capture ended";
}

void dock(ImGuiID space, ImVec2 size) {
    if (!ImGui::DockBuilderGetNode(space)) {
        ImGui::DockBuilderAddNode(space, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(space, size);
        auto center = space;
        const auto left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.20f, nullptr, &center);
        auto right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.27f, nullptr, &center);
        const auto table = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.43f, nullptr, &center);
        const auto detail = ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.56f, nullptr, &right);
        ImGui::DockBuilderDockWindow(capture_window, left);
        ImGui::DockBuilderDockWindow(timeline_window, center);
        ImGui::DockBuilderDockWindow(events_window, table);
        ImGui::DockBuilderDockWindow(detail_window, detail);
        ImGui::DockBuilderDockWindow(health_window, right);
        ImGui::DockBuilderFinish(space);
    }
    ImGui::DockSpace(space, ImVec2(0, 0), ImGuiDockNodeFlags_PassthruCentralNode);
}

class Dashboard {
public:
    void start_live() {
        for (const auto& view : views_) {
            if (!view->offline && !view->session.snapshot()->finished) {
                active_ = view->key;
                activate_ = view->key;
                return;
            }
        }
        if (!has_space()) return;
        TraceOptions options;
        options.mode = TraceOptions::Mode::balanced;
        options.service_feed = true;
        add("Live system capture", std::move(options));
    }

    bool replay_succeeded() const {
        return std::ranges::all_of(views_, [](const auto& view) {
            const auto data = view->session.snapshot();
            return !view->offline || (data->finished && data->status == ERROR_SUCCESS && data->total > 0);
        });
    }

    void show_activity() { page_ = 1; }
    void inspect_process(std::uint32_t pid) { show_activity(); performance_.inspect(pid); }
    void inspect_live_packets(std::uint32_t pid, int seconds) {
        show_activity();
        performance_.inspect(pid, true);
        initial_packet_seconds_ = seconds;
    }
    void show_network_activity() { page_ = 2; }
    void open_packet_file(std::filesystem::path file, std::uint32_t initial_frame = 0) {
        page_ = 2;
        packet_panel_ = true;
        packets_.open_file(std::move(file), initial_frame);
    }
    void show_trace_overview() { page_ = 3; trace_details_ = false; }
    void show_drivers() { page_ = 4; }
    void inspect_driver(std::string name) { show_drivers(); inspect_driver_ = std::move(name); }
    void show_disk() { page_ = 0; performance_.show_disk(); }
    DWORD disk_check() const {
        const auto* view = active_view();
        if (!view) return ERROR_NOT_FOUND;
        const auto snapshot = view->session.snapshot();
        if (snapshot->status != ERROR_SUCCESS) return snapshot->status;
        if (!snapshot->total) return ERROR_NOT_READY;
        return std::ranges::any_of(snapshot->disks, [](const auto& rate) {
            return rate.read_bytes_per_second > 0. || rate.write_bytes_per_second > 0.;
        }) ? ERROR_SUCCESS : ERROR_NO_DATA;
    }
    bool drivers_ready() const {
        const auto* active = active_view();
        const auto snapshot = active && (active->offline || active->local_driver_trace)
            ? active->session.snapshot() : network_snapshot();
        const bool offline = active && active->offline;
        return snapshot && std::ranges::any_of(snapshot->driver_profile.drivers, [offline](const auto& image) {
            return offline ? image.session_samples != 0
                : image.current_capacity && *image.current_capacity > 0;
        });
    }
    bool watched_transfers_ready() const { return performance_.watched_transfers_ready(); }
    bool process_detail_ready() const { return performance_.detail_ready(); }
    bool packet_file_ready() const { return packets_.file_has_frames(); }
    bool packet_decryption_ready() const { return packets_.frame_has_authenticated_data(); }
    bool live_packets_ready() const { return packets_.live_has_payloads(); }
    bool process_detail_transfers_ready() const { return performance_.detail_transfers_ready(); }
    bool driver_detail_ready() const {
        const auto* active = active_view();
        const auto snapshot = active && (active->offline || active->local_driver_trace)
            ? active->session.snapshot() : network_snapshot();
        return selected_driver_ && snapshot && std::ranges::any_of(snapshot->driver_profile.drivers, [&](const auto& driver) {
            return driver.path == *selected_driver_ && !driver.hotspots.empty();
        });
    }
    void watch(std::uint32_t pid) { performance_.request_watch(pid); }
    bool performance_ready() const { return performance_.ready(); }
    std::size_t ready_watches() const { return performance_.ready_watches(); }

    void open(std::wstring path) {
        if (!has_space()) {
            return;
        }
        auto label = utf8(std::filesystem::path(path).filename().wstring());
        TraceOptions options;
        if (_wcsicmp(std::filesystem::path(path).extension().c_str(), L".titan") == 0) {
            add(std::move(label), std::move(options), std::move(path));
        } else {
            options.input = std::move(path);
            add(std::move(label), std::move(options));
        }
        page_ = 3;
    }

    void draw(HWND owner, ID3D11Device* device) {
        performance_.set_device(device);
        if (theme_changed_) {
            set_theme(owner, dark_);
            theme_changed_ = false;
        }
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::SetNextWindowViewport(viewport->ID);
        constexpr auto workspace_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNavFocus;
        ImGui::Begin("##TITANWorkspace", nullptr, workspace_flags);
        const auto mark = ImGui::GetCursorScreenPos();
        const auto size = ImGui::GetFrameHeight();
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(mark, {mark.x + size, mark.y + size}, IM_COL32(33, 109, 102, 255), size * .22f);
        const auto foreground = IM_COL32(236, 252, 248, 255);
        draw->AddRectFilled({mark.x + size * .24f, mark.y + size * .26f},
                            {mark.x + size * .76f, mark.y + size * .40f}, foreground, size * .04f);
        draw->AddRectFilled({mark.x + size * .43f, mark.y + size * .4f},
                            {mark.x + size * .57f, mark.y + size * .75f}, foreground);
        ImGui::Dummy({size, size});
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("TITAN Kernel Observatory");
        constexpr const char* pages[] = {"Performance", "Process activity", "Network activity", "Trace", "Drivers"};
        for (int i = 0; i < std::size(pages); ++i) {
            ImGui::SameLine(0, i == 0 ? 28.f : 7.f);
            if (i == page_) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_Header));
            const bool current = i == page_;
            const bool selected = ImGui::Button(pages[i]);
            if (current) ImGui::PopStyleColor();
            if (selected && i != page_) {
                if (packet_panel_) packets_.close();
                packet_panel_ = false;
                page_ = i;
            }
        }
        const auto* theme = dark_ ? "Light theme" : "Dark theme";
        const auto theme_width = ImGui::CalcTextSize(theme).x + 2 * ImGui::GetStyle().FramePadding.x;
        const auto right = ImGui::GetWindowContentRegionMax().x - theme_width;
        if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x <= ImGui::GetWindowPos().x + right)
            ImGui::SameLine(right);
        if (ImGui::Button(theme)) {
            dark_ = !dark_;
            theme_changed_ = true;
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        if (packet_panel_) {
            packet_panel_ = packets_.draw(owner);
            ImGui::End();
            return;
        }
        const auto live = network_snapshot();
        performance_.set_network_source(live);
        if (page_ != 3) {
            if (page_ == 0) {
                const bool capturing = live && !live->finished && !live->status;
                performance_.draw_overview(capturing ? std::span<const DiskRate>(live->disks) : std::span<const DiskRate>{},
                    live && (live->trace.events_lost || live->trace.buffers_lost), capturing);
            }
            else if (page_ == 1) {
                if (performance_.draw_activity()) page_ = 0;
                if (auto target = performance_.take_packet_target()) {
                    packets_.open(std::move(*target), std::exchange(initial_packet_seconds_, 0));
                    packet_panel_ = true;
                }
            } else if (page_ == 2) {
                if (ImGui::Button("Open packet capture...")) {
                    if (auto file = choose_file(owner, FileDialog::open_packet)) open_packet_file(*file);
                }
                if (!packet_notice_.empty()) ImGui::TextWrapped("%s", packet_notice_.c_str());
                if ((!live || live->finished) && ImGui::Button("Start live capture")) start_live();
                network_.draw(live, [&](std::uint32_t pid, std::int64_t generation, const std::string& label) {
                    open_network_packets(*live, pid, generation, label);
                });
            } else {
                auto drivers = live;
                const auto* active = active_view();
                const bool offline = active && active->offline;
                if (offline || (active && active->local_driver_trace)) drivers = active->session.snapshot();
                draw_drivers(owner, drivers.get(), offline);
            }
            ImGui::End();
            return;
        }
        if (ImGui::Button("Open recording...")) {
            if (const auto file = choose_file(owner, FileDialog::open_trace)) {
                open(*file);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(trace_details_ ? "Trace overview" : "Detailed trace"))
            trace_details_ = !trace_details_;
        if (!message_.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(attention, "%s", message_.c_str());
        }
        tabs();
        if (!trace_details_) {
            auto* trace_view = active_view();
            if (!trace_view) {
                if (ImGui::Button("Start live capture")) start_live();
                ImGui::TextDisabled("Open a recording or start a live capture.");
            } else {
                const auto snapshot = trace_view->session.snapshot();
                if (!snapshot->finished && ImGui::Button(trace_view->offline ? "Cancel import" : "Stop capture")) {
                    trace_view->stop_requested = true;
                    trace_view->session.stop();
                }
                if (snapshot->finished) {
                    if (ImGui::Button("Start live capture")) start_live();
                }
                ImGui::SameLine();
                ImGui::Text("%llu events", static_cast<unsigned long long>(snapshot->total));
                ImGui::SameLine();
                auto& recent = trace_view->offline ? recent_recording_ : recent_live_;
                ImGui::Checkbox("Latest minute", &recent);
                if (snapshot->status != ERROR_SUCCESS && snapshot->status != ERROR_CANCELLED)
                    ImGui::TextWrapped("Capture failed. %s", utf8(windows_error(snapshot->status)).c_str());
                else draw_trace_overview(*snapshot, recent);
            }
            ImGui::End();
            return;
        }
        const auto space = ImGui::GetID("TITANDock");
        dock(space, ImGui::GetContentRegionAvail());
        ImGui::End();

        auto view = active_view();
        if (view) {
            view->sync();
        }
        capture(owner, view);
        timeline(view);
        events(owner, view);
        details(view);
        health(view);
    }

private:
    void open_network_packets(const Snapshot& snapshot, std::uint32_t pid, std::int64_t generation,
                              const std::string& label) {
        packet_notice_ = "This process instance is no longer available for packet capture.";
        if (snapshot.finished || snapshot.trace.clock_type != 1 || snapshot.trace.clock_frequency <= 0 ||
            generation <= 0) return;
        const auto identity = process_identity(pid);
        LARGE_INTEGER qpc{};
        if (!identity || !QueryPerformanceCounter(&qpc) || qpc.QuadPart < generation) return;
        FILETIME utc{};
        GetSystemTimePreciseAsFileTime(&utc);
        const auto now = filetime_ticks(utc);
        if (now < identity->creation) return;
        const auto process_age = static_cast<double>(now - identity->creation) / 10'000'000.;
        const auto trace_age = static_cast<double>(qpc.QuadPart - generation) /
            static_cast<double>(snapshot.trace.clock_frequency);
        if (process_age < trace_age) return;
        packets_.open(PacketTarget{*identity, label});
        packet_panel_ = true;
        packet_notice_.clear();
    }

    void refresh_driver_services() {
        using namespace std::chrono;
        if (driver_services_request_.valid() &&
            driver_services_request_.wait_for(seconds(0)) == std::future_status::ready) {
            try {
                driver_services_ = driver_services_request_.get();
            } catch (const std::exception&) {
                driver_services_.clear();
            }
        }
        const auto now = steady_clock::now();
        if (driver_services_request_.valid() || now < next_driver_services_refresh_) return;
        next_driver_services_refresh_ = now + seconds(5);
        try {
            driver_services_request_ = std::async(std::launch::async, running_driver_services);
        } catch (const std::exception&) {
            driver_services_.clear();
        }
    }

    void driver_capture_controls(HWND owner, bool offline) {
        auto* active = active_view();
        if (offline || !ImGui::TreeNode("Driver capture and refresh")) return;
        constexpr std::array rates{"250 ms", "500 ms", "1 second", "5 seconds"};
        constexpr std::array<unsigned, 4> intervals{250, 500, 1000, 5000};
        ImGui::SetNextItemWidth(130);
        if (ImGui::Combo("UI refresh", &driver_refresh_, rates.data(), static_cast<int>(rates.size())))
            for (auto& view : views_) view->session.set_refresh_interval(intervals[driver_refresh_]);
        const bool running = active && active->local_driver_trace && !active->session.snapshot()->finished;
        if (running) {
            if (ImGui::Button("Stop profiling")) active->session.stop();
        } else {
            constexpr std::array modes{"Lightweight", "Balanced", "Deep", "Custom"};
            ImGui::SetNextItemWidth(130);
            ImGui::Combo("Profile", &driver_mode_, modes.data(), static_cast<int>(modes.size()));
            if (driver_mode_ == 3) {
                ImGui::Checkbox("CPU samples", &driver_collectors_.cpu);
                ImGui::SameLine(); ImGui::Checkbox("Scheduler", &driver_collectors_.scheduler);
                ImGui::SameLine(); ImGui::Checkbox("Interrupts", &driver_collectors_.interrupts);
                ImGui::Checkbox("Disk ETW", &driver_collectors_.disk);
                ImGui::SameLine(); ImGui::Checkbox("File ETW", &driver_collectors_.files);
                ImGui::SameLine(); ImGui::Checkbox("Network ETW", &driver_collectors_.network);
                ImGui::Checkbox("Virtual memory ETW", &driver_collectors_.virtual_memory);
                ImGui::SameLine(); ImGui::Checkbox("Registry ETW", &driver_collectors_.registry);
                ImGui::SetNextItemWidth(130);
                ImGui::SliderInt("ETW buffer (KiB)", &driver_buffer_kb_, 16, 256);
                ImGui::SetNextItemWidth(130);
                ImGui::SliderInt("Maximum ETW buffers", &driver_buffer_count_, 8, 1024);
            }
            ImGui::BeginDisabled(driver_mode_ == 0 || driver_mode_ == 2 ||
                (driver_mode_ == 3 && !driver_collectors_.cpu));
            ImGui::Checkbox("CPU stacks", &driver_stacks_);
            ImGui::EndDisabled();
            ImGui::SameLine(); ImGui::Checkbox("Pool tracing", &driver_pool_);
            ImGui::SameLine(); ImGui::Checkbox("IRP dispatch tracing", &driver_irp_);
            const auto start = [&](std::wstring recording) {
                if (!has_space()) return;
                TraceOptions options;
                options.mode = driver_mode_ == 0 ? TraceOptions::Mode::lightweight :
                    driver_mode_ == 2 ? TraceOptions::Mode::deep :
                    driver_mode_ == 3 ? TraceOptions::Mode::custom : TraceOptions::Mode::balanced;
                options.custom = driver_collectors_;
                options.buffer_kb = driver_mode_ == 3 ? driver_buffer_kb_ : 64;
                options.max_buffers = driver_mode_ == 3 ? driver_buffer_count_ : 256;
                options.stack_sampling = driver_mode_ == 2 || (driver_stacks_ && driver_mode_ != 0 &&
                    (driver_mode_ != 3 || driver_collectors_.cpu));
                options.pool_tracing = driver_pool_;
                options.driver_io = driver_irp_;
                options.recording = std::move(recording);
                add("Driver profiling", std::move(options));
                if (active_view()) active_view()->session.set_refresh_interval(intervals[driver_refresh_]);
            };
            if (ImGui::Button("Start local profiling")) { start({}); ImGui::TreePop(); return; }
            ImGui::SameLine();
            if (ImGui::Button("Record profiling ETL…")) {
                if (auto path = choose_file(owner, FileDialog::record_trace)) start(std::move(*path));
                ImGui::TreePop();
                return;
            }
            ImGui::TextDisabled("Local profiling requires Windows ETW permissions. Boot ETLs can be opened from Trace.");
        }
        ImGui::TreePop();
    }

    void draw_drivers(HWND owner, const Snapshot* snapshot, bool offline) {
        const auto base = [](std::string_view path) { return path.substr(path.find_last_of("/\\") + 1); };
        const bool trace_available = snapshot && (!snapshot->status || snapshot->status == ERROR_CANCELLED);
        const bool using_services = !offline && (!trace_available || snapshot->driver_profile.drivers.empty());
        const bool live_actions = !offline && (using_services || (!snapshot->finished && !snapshot->status));
        if (offline && selected_driver_from_service_) selected_driver_.reset();
        if (!offline && (using_services || selected_driver_)) refresh_driver_services();

        static const Snapshot no_trace;
        const auto& trace = trace_available ? *snapshot : no_trace;
        const auto& inventory = using_services ? driver_services_ : trace.driver_profile.drivers;
        const auto select = [&](const DriverUsage& driver) {
            selected_driver_ = driver.path;
            selected_driver_from_service_ = using_services;
        };
        if (inspect_driver_) {
            const auto found = std::ranges::find_if(inventory, [&](const auto& driver) {
                return base(driver.path) == *inspect_driver_ || driver.path == *inspect_driver_;
            });
            if (found != inventory.end()) {
                select(*found);
                inspect_driver_.reset();
            }
        }
        if (selected_driver_ && selected_driver_from_service_ && !using_services) {
            const auto mapped = std::ranges::find_if(inventory, [&](const auto& driver) {
                return same_driver_image(*selected_driver_, driver.path);
            });
            if (mapped != inventory.end()) select(*mapped);
        }
        if (selected_driver_) {
            const bool check_unload = std::exchange(check_driver_unload_, false);
            if (ImGui::Button("Back to drivers")) { selected_driver_.reset(); return; }
            const auto& source = selected_driver_from_service_ ? driver_services_ : trace.driver_profile.drivers;
            const auto driver = std::ranges::find(source, *selected_driver_, &DriverUsage::path);
            if (driver != source.end()) {
                if (selected_driver_from_service_) ImGui::TextDisabled("Running Windows driver service");
                draw_driver_details(selected_driver_from_service_ ? no_trace : trace, *driver, dark_,
                    live_actions || selected_driver_from_service_, check_unload,
                    offline ? std::span<const DriverUsage>{} : std::span<const DriverUsage>{driver_services_});
            } else {
                ImGui::TextWrapped("%s", selected_driver_->c_str());
                ImGui::TextDisabled("This driver is no longer in the current inventory.");
            }
            return;
        }
        ImGui::SetWindowFontScale(1.65f);
        ImGui::TextUnformatted("Drivers");
        ImGui::SetWindowFontScale(1.f);
        ImGui::TextDisabled("%s", using_services ? "Windows service inventory" :
            (offline ? "Kernel images from the recording" : "Live kernel images"));
        if (snapshot && !trace_available)
            ImGui::TextWrapped("Capture failed. %s", utf8(windows_error(snapshot->status)).c_str());
        if (!offline && (!snapshot || snapshot->finished) && ImGui::Button("Start live capture")) start_live();
        driver_capture_controls(owner, offline);
        ImGui::SetNextItemWidth(340);
        ImGui::InputTextWithHint("##driver-search", "Search driver image or path", driver_search_.data(), driver_search_.size());
        ImGui::SameLine();
        if (using_services)
            ImGui::TextDisabled("%zu images", inventory.size());
        else if (trace.driver_profile.window_seconds)
            ImGui::TextDisabled("%zu images  |  %.0f s CPU window", inventory.size(), trace.driver_profile.window_seconds);
        if (trace.driver_profile.partial)
            ImGui::TextDisabled("Trace or correlation loss. Values cover delivered and attributable records.");
        if (!offline && ImGui::TreeNode("Collector health")) {
            const auto& health = trace.monitoring;
            if (health.service_cpu_pct) ImGui::Text("Service CPU  %.3f%% of system capacity", *health.service_cpu_pct);
            else ImGui::TextDisabled("Service CPU unavailable");
            if (health.service_working_set) ImGui::Text("Service working set  %.2f MiB", *health.service_working_set / 1048576.);
            if (health.service_private_bytes) ImGui::Text("Service private bytes  %.2f MiB", *health.service_private_bytes / 1048576.);
            if (health.events_per_second) ImGui::Text("Service processing  %.0f events/s", *health.events_per_second);
            if (health.driver_buffer_bytes) ImGui::Text("Driver lifecycle buffers  %llu B",
                static_cast<unsigned long long>(*health.driver_buffer_bytes));
            if (health.driver_initialization_ticks && trace.trace.clock_frequency > 0)
                ImGui::Text("TitanMonitor initialization  %.3f ms",
                    *health.driver_initialization_ticks * 1000. / trace.trace.clock_frequency);
            if (health.driver_bytes_per_second) ImGui::Text("Driver batch delivery  %.0f B/s", *health.driver_bytes_per_second);
            if (health.driver_full_drops && health.driver_busy_drops) ImGui::Text("Driver queue drops  %llu full · %llu busy",
                static_cast<unsigned long long>(*health.driver_full_drops),
                static_cast<unsigned long long>(*health.driver_busy_drops));
            ImGui::Text("Feed drops  %llu", static_cast<unsigned long long>(trace.trace.live_delivery_lost));
            ImGui::TreePop();
        }
        if (inventory.empty()) {
            if (using_services)
                ImGui::TextDisabled(driver_services_request_.valid() ? "Reading running driver services..." :
                                    "No running driver services are available.");
            else if (trace_available)
                ImGui::TextDisabled("The trace has no kernel image inventory.");
            return;
        }
        if (using_services) ImGui::TextDisabled("CPU usage will appear after the live capture delivers kernel samples.");
        else if (!trace.driver_profile.delivered_samples) ImGui::TextDisabled("Waiting for CPU profile samples.");
        else if (!trace.driver_profile.sampling_interval_100ns)
            ImGui::TextDisabled("CPU usage requires the Windows profiling interval. Show Sample share from the table header.");
        const auto samples_total = using_services ? 0 : trace.driver_profile.delivered_samples;
        ImGui::Checkbox("Loaded only", &only_loaded_drivers_);
        ImGui::SameLine();
        ImGui::Checkbox("Compare selected", &compare_drivers_);
        ImGui::SameLine();
        ImGui::TextDisabled("%zu selected · Ctrl-click to select", driver_selection_.size());
        const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable |
                           ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp |
                           ImGuiTableFlags_Hideable | ImGuiTableFlags_Reorderable;
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(8, 4));
        if (!ImGui::BeginTable("Driver profile table", 15, flags, ImVec2(-1, -1))) {
            ImGui::PopStyleVar();
            return;
        }
        ImGui::TableSetupColumn("Driver", 0, 1.8f);
        ImGui::TableSetupColumn("Status", 0, .8f);
        ImGui::TableSetupColumn("CPU usage", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, .9f);
        ImGui::TableSetupColumn("Sample share", ImGuiTableColumnFlags_DefaultHide | ImGuiTableColumnFlags_PreferSortDescending, .9f);
        ImGui::TableSetupColumn("Samples", ImGuiTableColumnFlags_DefaultHide | ImGuiTableColumnFlags_PreferSortDescending, .65f);
        constexpr auto optional_column = ImGuiTableColumnFlags_DefaultHide | ImGuiTableColumnFlags_PreferSortDescending;
        ImGui::TableSetupColumn("CPU time (s)", optional_column);
        ImGui::TableSetupColumn("Paged pool (B)", optional_column);
        ImGui::TableSetupColumn("Nonpaged pool (B)", optional_column);
        ImGui::TableSetupColumn("Peak pool (B)", optional_column);
        ImGui::TableSetupColumn("DPC (ms)", ImGuiTableColumnFlags_PreferSortDescending, .8f);
        ImGui::TableSetupColumn("ISR (ms)", ImGuiTableColumnFlags_PreferSortDescending, .8f);
        ImGui::TableSetupColumn("DPC P99 (us)", optional_column);
        ImGui::TableSetupColumn("Thread IDs", optional_column);
        ImGui::TableSetupColumn("Trace coverage", ImGuiTableColumnFlags_DefaultHide | ImGuiTableColumnFlags_NoSort);
        ImGui::TableSetupColumn("Image path", ImGuiTableColumnFlags_DefaultHide, 2.1f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        std::vector<const DriverUsage*> rows;
        for (const auto& driver : inventory) {
            if (only_loaded_drivers_ && !using_services && !driver.active) continue;
            if (compare_drivers_ && !driver_selection_.contains(driver.path)) continue;
            if (matches(driver.path, driver_search_.data())) rows.push_back(&driver);
        }
        if (rows.empty()) {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("No matching drivers");
        }
        const auto* sort = ImGui::TableGetSortSpecs();
        const auto column = sort && sort->SpecsCount ? sort->Specs[0].ColumnIndex : 2;
        const bool ascending = sort && sort->SpecsCount && sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
        const auto status = [&](const DriverUsage& driver) {
            if (using_services || driver.active) return "Loaded";
            if (driver.lifecycle_uncertain) return "Uncertain";
            return driver.image && driver.image->unload_seconds ? "Unloaded" : "Unavailable";
        };
        const auto usage = [&](const DriverUsage& driver, int index) -> std::optional<double> {
            const bool sampled = samples_total && driver.sampled_window;
            switch (index) {
            case 2: return driver.current_capacity;
            case 3: return sampled ? std::optional(100. * driver.samples / samples_total) : std::nullopt;
            case 4: return sampled ? std::optional(double(driver.samples)) : std::nullopt;
            case 5: return driver.estimated_cpu_seconds;
            case 6: return driver.pool.allocations ? std::optional(double(driver.pool.paged)) : std::nullopt;
            case 7: return driver.pool.allocations ? std::optional(double(driver.pool.nonpaged)) : std::nullopt;
            case 8: return driver.pool.allocations ? std::optional(double(driver.pool.peak)) : std::nullopt;
            case 9: return driver.dpc_seconds > 0 ? std::optional(1000. * driver.dpc_seconds) : std::nullopt;
            case 10: return driver.isr_seconds > 0 ? std::optional(1000. * driver.isr_seconds) : std::nullopt;
            case 11: return driver.dpc.recent ? std::optional(1e6 * driver.dpc.recent->p99) : std::nullopt;
            case 12: return driver.sampled_threads ? std::optional(double(driver.sampled_threads)) : std::nullopt;
            default: return {};
            }
        };
        std::ranges::sort(rows, [&](const auto* a, const auto* b) {
            if (column == 0 && base(a->path) != base(b->path))
                return ascending ? base(a->path) < base(b->path) : base(a->path) > base(b->path);
            if (column == 1) {
                const int order = std::string_view(status(*a)).compare(status(*b));
                if (order) return ascending ? order < 0 : order > 0;
            }
            const auto left = usage(*a, column), right = usage(*b, column);
            if (left.has_value() != right.has_value()) return left.has_value();
            if (left != right) return ascending ? left < right : left > right;
            if (column == 2 && a->samples != b->samples) return ascending ? a->samples < b->samples : a->samples > b->samples;
            if (column == 14 && !ascending) return a->path > b->path;
            return a->path < b->path;
        });
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& driver = *rows[i];
            auto label = std::string(base(driver.path));
            std::ranges::replace(label, '#', ' ');
            label += "###driver";
            ImGui::PushID(driver.path.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            bool selected = driver_selection_.contains(driver.path);
            const auto toggle = [&] {
                if (selected) driver_selection_.erase(driver.path);
                else if (driver_selection_.size() < 32) driver_selection_.insert(driver.path);
            };
            if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_SpanAllColumns)) {
                if (ImGui::GetIO().KeyCtrl) toggle();
                else select(driver);
            }
            if (ImGui::BeginPopupContextItem("##driver-actions", ImGuiPopupFlags_MouseButtonRight)) {
                if (ImGui::MenuItem("Driver details")) select(driver);
                if (ImGui::MenuItem(selected ? "Remove from comparison" : "Select for comparison")) toggle();
                if (ImGui::MenuItem("Request driver unload…", nullptr, false, live_actions)) {
                    select(driver);
                    check_driver_unload_ = true;
                }
                ImGui::EndPopup();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ImGui::SetTooltip("%s", driver.path.c_str());
            if (ImGui::TableSetColumnIndex(1)) ImGui::TextUnformatted(status(driver));
            for (int metric = 2; metric <= 12; ++metric) {
                if (!ImGui::TableSetColumnIndex(metric)) continue;
                if (const auto value = usage(driver, metric)) {
                    if (metric == 2) {
                        if (*value > 0) ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                            ImGui::ColorConvertFloat4ToU32({.15f, .52f, .68f, static_cast<float>(std::min(.28, .10 + *value / 180.))}));
                        if (*value > 0 && *value < .01) ImGui::TextUnformatted("<0.01%");
                        else ImGui::Text("%.2f%%", *value);
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip(
                            "Sampled share of total system capacity over %u of %.0f seconds. Idle threads excluded.",
                            driver.capacity_window_seconds, trace.driver_profile.window_seconds);
                    }
                    else if (metric == 3) ImGui::Text("%.2f%%", *value);
                    else if (metric == 4 || (metric >= 6 && metric <= 8) || metric == 12) ImGui::Text("%.0f", *value);
                    else ImGui::Text("%.3f", *value);
                } else {
                    ImGui::TextDisabled("-");
                    if (metric == 2 && ImGui::IsItemHovered()) ImGui::SetTooltip(
                        "A CPU estimate requires attributed samples, a profiling interval and logical CPU count.");
                }
            }
            if (ImGui::TableSetColumnIndex(13))
                ImGui::TextUnformatted(using_services ? "SCM" : (trace.driver_profile.partial ? "Partial ETW" : "ETW"));
            if (ImGui::TableSetColumnIndex(14)) {
                ImGui::TextUnformatted(driver.path.c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", driver.path.c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
        ImGui::PopStyleVar();
    }

    std::shared_ptr<const Snapshot> network_snapshot() const {
        if (const auto* active = active_view(); active && active->network_source) {
            const auto snapshot = active->session.snapshot();
            if (!snapshot->finished) return snapshot;
        }
        std::shared_ptr<const Snapshot> last;
        for (const auto& view : views_ | std::views::reverse) {
            if (!view->network_source) continue;
            auto snapshot = view->session.snapshot();
            if (!snapshot->finished) return snapshot;
            if (!last) last = std::move(snapshot);
        }
        return last;
    }

    View* active_view() const {
        const auto position = std::ranges::find_if(views_, [&](const auto& view) { return view->key == active_; });
        return position == views_.end() ? nullptr : position->get();
    }

    bool has_space() {
        if (views_.size() < session_limit) {
            return true;
        }
        message_ = "Close a session to open another.";
        return false;
    }

    void add(std::string label, TraceOptions options, std::wstring archive = {}) {
        try {
            const auto key = ++sequence_;
            auto view = std::make_unique<View>(key, std::move(label), std::move(options), std::move(archive));
            view->sync();
            views_.push_back(std::move(view));
            active_ = key;
            activate_ = key;
            message_.clear();
        } catch (const std::exception& error) {
            message_ = error.what();
        }
    }

    void tabs() {
        if (views_.empty()) {
            return;
        }
        std::optional<std::uint32_t> closed;
        if (ImGui::BeginTabBar("Sessions", ImGuiTabBarFlags_Reorderable)) {
            for (auto& view : views_) {
                bool open = true;
                const auto label = view->label + "###capture-" + std::to_string(view->key);
                const bool can_close = view->session.snapshot()->finished;
                const auto flags = view->key == activate_ ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                if (ImGui::BeginTabItem(label.c_str(), can_close ? &open : nullptr, flags)) {
                    active_ = view->key;
                    ImGui::EndTabItem();
                }
                if (!open) {
                    closed = view->key;
                }
            }
            ImGui::EndTabBar();
            activate_ = 0;
        }
        if (closed) {
            std::erase_if(views_, [&](const auto& view) { return view->key == *closed; });
            if (active_ == *closed) {
                active_ = views_.empty() ? 0U : views_.front()->key;
            }
            message_.clear();
        }
    }

    void capture(HWND, View* view) {
        if (ImGui::Begin(capture_window)) {
            ImGui::SeparatorText("New capture");
            ImGui::TextWrapped("TitanService provides live system, driver, disk and network events.");
            if (ImGui::Button("Connect to live capture", ImVec2(-1, 0))) start_live();
            if (view) {
                ImGui::Spacing();
                ImGui::SeparatorText("Active session");
                ImGui::TextColored(view->data->status ? attention : accent, "%s", status_text(*view));
                if (!view->session.snapshot()->finished) {
                    ImGui::BeginDisabled(view->stop_requested);
                    if (ImGui::Button(view->offline ? "Cancel import" : "Stop capture", ImVec2(-1, 0))) {
                        view->stop_requested = true;
                        view->session.stop();
                    }
                    ImGui::EndDisabled();
                }
                if (ImGui::Button(view->frozen ? "Resume view" : "Freeze view", ImVec2(-1, 0))) {
                    view->frozen = !view->frozen;
                }
                ImGui::SeparatorText("Event filters");
                ImGui::SetNextItemWidth(-1);
                view->dirty |= ImGui::InputTextWithHint("##pid", "PID", view->pid.data(), view->pid.size(),
                                                      ImGuiInputTextFlags_CharsDecimal);
                ImGui::SetNextItemWidth(-1);
                view->dirty |= ImGui::InputTextWithHint("##instancefilter", "Event type or name",
                    view->search.data(), view->search.size());
                ImGui::BeginDisabled(!view->range.has_value());
                view->dirty |= ImGui::Checkbox("Selected time range", &view->range_only);
                ImGui::EndDisabled();
                ImGui::SeparatorText("Visible tracks");
                for (std::size_t track = 0; track < track_count; ++track) {
                    ImGui::PushStyleColor(ImGuiCol_CheckMark, track_colors[track]);
                    view->dirty |= ImGui::Checkbox(track_name(static_cast<Track>(track)), &view->tracks[track]);
                    ImGui::PopStyleColor();
                }
            }
        }
        ImGui::End();
    }

    static void plot(View& view, std::size_t track) {
        const auto kind = static_cast<Track>(track);
        ImGui::PushID(static_cast<int>(track));
        ImGui::TextColored(track_colors[track], "%s", track_name(kind));
        ImGui::SameLine();
        ImGui::TextDisabled("%llu", static_cast<unsigned long long>(view.data->counts[track]));
        if (ImPlot::BeginPlot("##track", ImVec2(-1, ImGui::GetTextLineHeight() * 5.3f), ImPlotFlags_NoLegend)) {
            ImPlot::SetupAxes(nullptr, nullptr, ImPlotAxisFlags_None,
                ImPlotAxisFlags_AutoFit | ImPlotAxisFlags_NoSideSwitch | ImPlotAxisFlags_Lock);
            ImPlot::SetupAxisLinks(ImAxis_X1, &view.minimum, &view.maximum);
            ImPlot::SetupAxisLimits(ImAxis_Y1, 0, 1);
            ImPlot::SetupAxisFormat(ImAxis_X1, "%.4g s");
            ImPlot::SetupAxisFormat(ImAxis_Y1, "%.0f");
            ImPlot::SetupFinish();
            const auto& series = view.points[track];
            if (!series.times.empty()) {
                ImPlot::SetNextFillStyle(track_colors[track], 0.8f);
                ImPlot::PlotBars("Records", series.times.data(), series.values.data(),
                                 static_cast<int>(series.times.size()), view.data->bucket_width * 0.87);
            }
            const auto hovered = ImPlot::IsPlotHovered();
            if (hovered) {
                view.cursor = ImPlot::GetPlotMousePos().x;
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    view.selecting = kind;
                    view.start_selection = *view.cursor;
                    view.range.reset();
                    view.dirty = true;
                }
                if (ImGui::GetIO().MouseWheel != 0 || ImGui::IsMouseDragging(ImGuiMouseButton_Middle) ||
                    ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
                    view.fit = false;
                }
            }
            if (view.selecting == kind && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                const auto time = std::clamp(ImPlot::GetPlotMousePos().x, view.minimum, view.maximum);
                view.range = Bounds{std::min(view.start_selection, time), std::max(view.start_selection, time)};
                view.dirty = true;
            }
            const auto limits = ImPlot::GetPlotLimits();
            auto* painter = ImPlot::GetPlotDrawList();
            ImPlot::PushPlotClipRect();
            if (view.range) {
                const auto left = ImPlot::PlotToPixels(view.range->before, limits.Y.Max);
                const auto right = ImPlot::PlotToPixels(view.range->after, limits.Y.Min);
                painter->AddRectFilled(left, right, IM_COL32(97, 183, 199, 35));
            }
            if (view.cursor) {
                painter->AddLine(ImPlot::PlotToPixels(*view.cursor, limits.Y.Min),
                    ImPlot::PlotToPixels(*view.cursor, limits.Y.Max), IM_COL32(135, 215, 213, 135));
            }
            ImPlot::PopPlotClipRect();
            ImPlot::EndPlot();
        }
        ImGui::PopID();
    }

    static void timeline(View* view) {
        if (ImGui::Begin(timeline_window)) {
            if (!view || view->data->buckets.empty()) {
                ImGui::TextDisabled("%s", view ? "Waiting for timestamped records" : "Open an ETL or start a capture.");
            } else {
                ImGui::TextUnformatted("Observed ETW records");
                ImGui::SameLine();
                ImGui::TextDisabled("%.3g ms buckets", view->data->bucket_width * 1000.0);
                if (view->data->trace.loss_known &&
                    (view->data->trace.events_lost || view->data->trace.buffers_lost)) {
                    ImGui::TextColored(attention, "ETW loss reported. The affected time intervals are unknown.");
                }
                if (ImGui::Button("Fit trace")) {
                    view->fit_range();
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(!view->range || view->range->after <= view->range->before);
                if (ImGui::Button("Zoom to selection")) {
                    view->fit = false;
                    view->minimum = view->range->before;
                    view->maximum = view->range->after;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(!view->range);
                if (ImGui::Button("Clear selection")) {
                    view->range.reset();
                    view->dirty = true;
                }
                ImGui::EndDisabled();
                ImGui::TextDisabled("Wheel to zoom. Middle drag to pan. Left drag to select.");
                if (view->range) {
                    ImGui::Text("%.6f to %.6f s  (%.3f ms)", view->range->before, view->range->after,
                                (view->range->after - view->range->before) * 1000);
                } else if (view->cursor) {
                    ImGui::Text("Cursor %.6f s", *view->cursor);
                } else {
                    ImGui::TextDisabled("Cursor -");
                }
                if (!view->cpu_lanes.empty()) {
                    ImGui::Checkbox("Execution tracks", &view->show_execution);
                    if (view->show_execution) {
                        ImGui::SameLine();
                        if (ImGui::Checkbox("Group by thread", &view->by_thread)) {
                            view->first_lane = 0;
                        }
                        if (view->by_thread) {
                            execution(*view, view->thread_lanes, [](const auto& key) {
                                return "TID " + id_text(key.first);
                            });
                        } else {
                            execution(*view, view->cpu_lanes, [](auto cpu) {
                                return "CPU " + std::to_string(cpu);
                            });
                        }
                    }
                }
                for (std::size_t track = 0; track < track_count; ++track) {
                    if (view->tracks[track]) {
                        plot(*view, track);
                    }
                }
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    view->selecting.reset();
                }
            }
        }
        ImGui::End();
    }

    template <class Lanes, class Label>
    static void execution(View& view, const Lanes& lanes, Label label) {
        constexpr int visible_lanes = 8;
        const auto count = static_cast<int>(lanes.size());
        view.first_lane = std::clamp(view.first_lane, 0, std::max(0, count - visible_lanes));
        if (count > visible_lanes) {
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
            ImGui::SliderInt("First lane", &view.first_lane, 0, count - visible_lanes);
        }
        const auto shown = std::min(count, visible_lanes);
        std::array<double, visible_lanes> positions{};
        std::array<std::string, visible_lanes> names;
        std::array<const char*, visible_lanes> labels{};
        std::array<const std::vector<const Row*>*, visible_lanes> rows{};
        auto lane = std::next(lanes.begin(), view.first_lane);
        for (int i = 0; i < shown; ++i, ++lane) {
            positions[i] = static_cast<double>(i);
            names[i] = label(lane->first);
            labels[i] = names[i].c_str();
            rows[i] = &lane->second;
        }
        ImGui::TextDisabled("Reconstructed scheduler intervals from retained records");
        const float height = ImGui::GetTextLineHeightWithSpacing() * (2.8f + static_cast<float>(shown));
        if (!ImPlot::BeginPlot("##execution", ImVec2(-1, height), ImPlotFlags_NoLegend)) {
            return;
        }
        ImPlot::SetupAxes(nullptr, nullptr, ImPlotAxisFlags_None,
                          ImPlotAxisFlags_Lock | ImPlotAxisFlags_Invert | ImPlotAxisFlags_NoGridLines);
        ImPlot::SetupAxisLinks(ImAxis_X1, &view.minimum, &view.maximum);
        ImPlot::SetupAxisLimits(ImAxis_Y1, -0.5, static_cast<double>(shown) - 0.5, ImPlotCond_Always);
        ImPlot::SetupAxisTicks(ImAxis_Y1, positions.data(), shown, labels.data());
        ImPlot::SetupAxisFormat(ImAxis_X1, "%.4g s");
        ImPlot::SetupFinish();
        auto* draw = ImPlot::GetPlotDrawList();
        const auto limits = ImPlot::GetPlotLimits();
        const auto mouse = ImPlot::GetPlotMousePos();
        const bool hovered = ImPlot::IsPlotHovered();
        ImPlot::PushPlotClipRect();
        if (hovered) {
            view.cursor = mouse.x;
            if (ImGui::GetIO().MouseWheel != 0 || ImGui::IsMouseDragging(ImGuiMouseButton_Middle) ||
                ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
                view.fit = false;
            }
        }
        const Row* under_cursor = nullptr;
        for (int i = 0; i < shown; ++i) {
            const auto y = positions[i];
            for (const auto* row : *rows[i]) {
                const auto& slice = *row->observation.running;
                if (slice.end < limits.X.Min || slice.begin > limits.X.Max) {
                    continue;
                }
                const auto p0 = ImPlot::PlotToPixels(std::max(slice.begin, limits.X.Min), y - 0.35);
                const auto p1 = ImPlot::PlotToPixels(std::min(slice.end, limits.X.Max), y + 0.35);
                const auto color_key = slice.thread.start ? static_cast<std::uint64_t>(slice.thread.start) :
                                       static_cast<std::uint64_t>(slice.thread.id);
                const auto color = slice.thread.id == 0 ? ImVec4{0.25f, 0.30f, 0.37f, 1} :
                    track_colors[color_key % track_colors.size()];
                draw->AddRectFilled(p0, ImVec2(std::max(p1.x, p0.x + 1), p1.y), ImGui::GetColorU32(color));
                if (hovered && mouse.x >= slice.begin && mouse.x < slice.end &&
                    mouse.y >= y - 0.35 && mouse.y <= y + 0.35) {
                    under_cursor = row;
                }
            }
        }
        if (view.cursor) {
            draw->AddLine(ImPlot::PlotToPixels(*view.cursor, limits.Y.Min),
                          ImPlot::PlotToPixels(*view.cursor, limits.Y.Max), IM_COL32(135, 215, 213, 135));
        }
        for (auto time = std::lower_bound(view.gaps.begin(), view.gaps.end(), limits.X.Min);
             time != view.gaps.end() && *time <= limits.X.Max; ++time) {
            draw->AddLine(ImPlot::PlotToPixels(*time, limits.Y.Min),
                          ImPlot::PlotToPixels(*time, limits.Y.Max), IM_COL32(242, 154, 111, 155));
        }
        ImPlot::PopPlotClipRect();
        if (under_cursor) {
            const auto& slice = *under_cursor->observation.running;
            ImGui::SetTooltip("CPU %u  TID %s  PID %s\n%.3f us reconstructed", slice.cpu,
                id_text(slice.thread.id).c_str(), id_text(slice.process.id).c_str(), (slice.end - slice.begin) * 1e6);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                view.selected = *under_cursor;
            }
        }
        ImPlot::EndPlot();
    }

    static void events(HWND owner, View* view) {
        if (ImGui::Begin(events_window)) {
            if (view) {
                view->filter();
                ImGui::Text("%zu matching retained records", view->rows.size());
                ImGui::SameLine();
                ImGui::BeginDisabled(view->rows.empty());
                if (ImGui::SmallButton("Export CSV...")) {
                    if (const auto path = choose_file(owner, FileDialog::export_csv);
                        path && !write_csv(*path, view->rows)) {
                        MessageBoxW(owner, L"Could not write the selected CSV path.", L"TITAN Kernel Observatory", MB_ICONERROR);
                    }
                }
                ImGui::EndDisabled();
                auto flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                    ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable | ImGuiTableFlags_SizingFixedFit;
                if (ImGui::BeginTable("Records", 6, flags)) {
                    ImGui::TableSetupColumn("Time (s)", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("-000.000000").x);
                    ImGui::TableSetupColumn("Type");
                    ImGui::TableSetupColumn("PID");
                    ImGui::TableSetupColumn("TID");
                    ImGui::TableSetupColumn("CPU");
                    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupScrollFreeze(0, 1);
                    ImGui::TableHeadersRow();
                    ImGuiListClipper clipper;
                    clipper.Begin(static_cast<int>(view->rows.size()));
                    while (clipper.Step()) {
                        for (auto index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                            const auto& row = *view->rows[static_cast<std::size_t>(index)];
                            const auto& event = row.event;
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::PushID(static_cast<int>(row.id));
                            char time[40];
                            std::snprintf(time, sizeof(time), "%.6f", event.seconds);
                            if (ImGui::Selectable(time, view->selected && view->selected->id == row.id,
                                                  ImGuiSelectableFlags_SpanAllColumns)) {
                                view->selected = row;
                                view->cursor = event.seconds;
                            }
                            ImGui::PopID();
                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextColored(track_colors[static_cast<std::size_t>(track_for(event.kind))],
                                               "%s", kind_name(event.kind));
                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextUnformatted(id_text(event.pid).c_str());
                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextUnformatted(id_text(event.tid).c_str());
                            ImGui::TableSetColumnIndex(4);
                            ImGui::TextUnformatted(id_text(event.cpu).c_str());
                            ImGui::TableSetColumnIndex(5);
                            const auto newline = event.name.find_first_of("\r\n");
                            ImGui::TextUnformatted(event.name.data(), event.name.data() + std::min(newline, event.name.size()));
                        }
                    }
                    ImGui::EndTable();
                }
            } else {
                ImGui::TextDisabled("No session selected.");
            }
        }
        ImGui::End();
    }

    void details(const View* view) {
        if (ImGui::Begin(detail_window)) {
            if (view && view->selected) {
                const auto& event = view->selected->event;
                ImGui::TextColored(accent, "%s", kind_name(event.kind));
                if (!event.name.empty()) {
                    ImGui::TextWrapped("%s", event.name.c_str());
                }
                ImGui::Text("Time %.9f s", event.seconds);
                ImGui::Text("Raw timestamp %lld", static_cast<long long>(event.raw));
                ImGui::Text("PID %s   TID %s   CPU %s", id_text(event.pid).c_str(),
                            id_text(event.tid).c_str(), id_text(event.cpu).c_str());
                if (event.peer != unknown_id) {
                    ImGui::Text("Related ID %s", id_text(event.peer).c_str());
                }
                ImGui::Text("Event %u   Opcode %u   Version %u", static_cast<unsigned>(event.id),
                            static_cast<unsigned>(event.opcode), static_cast<unsigned>(event.version));
                if (event.has_value) {
                    ImGui::Text("Event value %llu", static_cast<unsigned long long>(event.value));
                }
                if (event.address) {
                    ImGui::Text(event.address_opaque ? "Image ID %llu" : "Address 0x%016llX",
                        static_cast<unsigned long long>(event.address));
                }
                ImGui::TextDisabled("%s", record_quality(event));
                if (event.has_duration) {
                    if (event.kind == Kind::driver)
                        ImGui::Text("Callback to ETW delivery %.3f us", event.duration_seconds * 1e6);
                    else
                        ImGui::Text("Observed duration %.3f us", event.duration_seconds * 1e6);
                }
                if (event.kind == Kind::driver) {
                    ImGui::Text("Sequence %llu   CPU %u:%u", static_cast<unsigned long long>(event.source_sequence),
                        static_cast<unsigned>(event.cpu_group), static_cast<unsigned>(event.cpu_number));
                    ImGui::Text("Flags 0x%08X   Status 0x%08X", event.source_flags,
                        static_cast<unsigned>(event.source_status));
                    if (!view->offline && event.pid != unknown_id && event.pid > 4 &&
                        ImGui::Button("Find current PID in Process activity")) {
                        performance_.find_process(event.pid);
                        page_ = 1;
                    }
                }
                if (event.rundown) {
                    ImGui::TextDisabled("Rundown");
                }
                if (view->selected->detail_truncated) {
                    ImGui::TextWrapped("The dashboard truncated the retained record details.");
                }
                const auto& observed = view->selected->observation;
                if (observed.running) {
                    const auto& interval = *observed.running;
                    ImGui::SeparatorText("Scheduler reconstruction");
                    ImGui::Text("CPU %u   Running TID %s", interval.cpu, id_text(interval.thread.id).c_str());
                    ImGui::Text("PID %s", id_text(interval.process.id).c_str());
                    ImGui::Text("Start %.6f s", interval.begin);
                    ImGui::Text("End %.6f s", interval.end);
                    ImGui::Text("Elapsed %.3f us", (interval.end - interval.begin) * 1e6);
                    ImGui::Text("Wait reason %u   State %u", static_cast<unsigned>(interval.wait_reason),
                                static_cast<unsigned>(interval.thread_state));
                }
                if (observed.ready_seconds) {
                    ImGui::Text("Reconstructed ready delay %.3f us", *observed.ready_seconds * 1e6);
                }
                if (observed.instrumented_seconds) {
                    ImGui::Text("Instrumented wall duration %.3f us", *observed.instrumented_seconds * 1e6);
                }
                if (!observed.module.empty()) {
                    ImGui::TextWrapped("Instruction address matched module %s", observed.module.c_str());
                }
                ImGui::SeparatorText("Provider and activity");
                ImGui::TextWrapped("%s", guid_text(event.provider).c_str());
                ImGui::TextWrapped("%s", guid_text(event.activity).c_str());
                ImGui::SeparatorText("Stack");
                if (event.related_raw) {
                    ImGui::Text("Related timestamp %lld", static_cast<long long>(event.related_raw));
                }
                const auto* frames = &event.frames;
                if (frames->empty() && event.kind == Kind::sample) {
                    const auto stack = view->stacks.find({event.raw, event.tid});
                    if (stack != view->stacks.end() && stack->second) {
                        frames = &stack->second->event.frames;
                        ImGui::TextDisabled("Linked by original timestamp and thread.");
                    }
                }
                if (frames->empty()) {
                    ImGui::TextDisabled("No frames in this record.");
                }
                for (std::size_t i = 0; i < frames->size(); ++i) {
                    ImGui::Text("%zu   0x%016llX", i, static_cast<unsigned long long>((*frames)[i]));
                }
            } else {
                ImGui::TextDisabled("Select a record in the event stream.");
            }
        }
        ImGui::End();
    }

    static void health(const View* view) {
        if (ImGui::Begin(health_window)) {
            if (view) {
                const auto& data = *view->data;
                ImGui::TextColored(data.status ? attention : accent, "%s", status_text(*view));
                if (data.status != ERROR_SUCCESS && data.status != ERROR_CANCELLED) {
                    ImGui::TextWrapped("%s", utf8(windows_error(data.status)).c_str());
                }
                if (view->frozen) {
                    ImGui::TextDisabled("Display frozen");
                }
                ImGui::Spacing();
                ImGui::Text("Delivered records %llu", static_cast<unsigned long long>(data.total));
                ImGui::Text("Retained rows %zu / %zu", data.rows.size(), retained_events);
                if (data.evicted) {
                    ImGui::TextWrapped("%llu older rows have left the event table. The timeline still includes their counts.",
                                       static_cast<unsigned long long>(data.evicted));
                }
                ImGui::Text("Reconstruction gaps %llu", static_cast<unsigned long long>(data.scheduling_gaps));
                ImGui::SeparatorText("ETW");
                if (data.finished || data.total) {
                    ImGui::Text("Malformed records %llu", static_cast<unsigned long long>(data.trace.malformed));
                    ImGui::Text("Out-of-order records %llu", static_cast<unsigned long long>(data.trace.out_of_order));
                    if (data.trace.late_delivered || data.trace.reorder_forced)
                        ImGui::TextColored(attention, "Late delivered %llu   Reorder pressure %llu",
                            static_cast<unsigned long long>(data.trace.late_delivered),
                            static_cast<unsigned long long>(data.trace.reorder_forced));
                    if (data.trace.loss_known) {
                        const auto color = data.trace.events_lost || data.trace.buffers_lost ? attention : accent;
                        ImGui::TextColored(color, "Events lost %llu", static_cast<unsigned long long>(data.trace.events_lost));
                        ImGui::TextColored(color, "Buffers lost %llu", static_cast<unsigned long long>(data.trace.buffers_lost));
                    } else {
                        ImGui::TextDisabled("Loss counters unavailable.");
                    }
                    if (data.trace.partial_recording) ImGui::TextColored(attention, "Partial recording");
                    if (data.trace.retention_evicted)
                        ImGui::TextColored(attention, "Archive evictions %llu",
                            static_cast<unsigned long long>(data.trace.retention_evicted));
                    if (data.trace.live_delivery_lost)
                        ImGui::TextColored(attention, "Local feed dropped %llu records",
                            static_cast<unsigned long long>(data.trace.live_delivery_lost));
                    if (data.trace.clock_frequency > 0) {
                        ImGui::Text("Clock frequency %lld Hz", static_cast<long long>(data.trace.clock_frequency));
                    }
                } else {
                    ImGui::TextDisabled("ETW integrity totals pending.");
                }
                if (!view->recording.empty()) {
                    ImGui::SeparatorText("ETL recording");
                    ImGui::TextWrapped("%s", view->recording.c_str());
                }
            } else {
                ImGui::TextDisabled("No session selected.");
            }
        }
        ImGui::End();
    }

    std::vector<std::unique_ptr<View>> views_;
    std::string message_;
    std::uint32_t sequence_{};
    std::uint32_t active_{};
    std::uint32_t activate_{};
    Performance performance_;
    NetworkActivity network_;
    std::array<char, 128> driver_search_{};
    std::set<std::string> driver_selection_;
    bool only_loaded_drivers_{}, compare_drivers_{}, driver_stacks_{}, driver_pool_{}, driver_irp_{};
    int driver_mode_{1}, driver_refresh_{1};
    int driver_buffer_kb_{64}, driver_buffer_count_{256};
    TraceOptions::CustomCollectors driver_collectors_;
    std::optional<std::string> selected_driver_, inspect_driver_;
    std::vector<DriverUsage> driver_services_;
    std::future<std::vector<DriverUsage>> driver_services_request_;
    std::chrono::steady_clock::time_point next_driver_services_refresh_{};
    bool check_driver_unload_{}, selected_driver_from_service_{};
    PacketInspector packets_;
    bool packet_panel_{};
    int initial_packet_seconds_{};
    std::string packet_notice_;
    int page_{};
    bool dark_{}, theme_changed_{};
    bool trace_details_{}, recent_live_{true}, recent_recording_{};
};

}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    using namespace titan::dashboard;
    std::chrono::milliseconds smoke{};
    bool explicit_input{}, check_standard_user{};
    bool check_performance{};
    bool check_disk{};
    bool check_drivers{}, check_transfers{}, check_detail{}, check_detail_transfers{}, check_driver_detail{}, check_packet_file{};
    bool check_packet_decryption{};
    bool check_live_packets{};
    unsigned live_packet_pid{}, live_packet_seconds{};
    unsigned check_watched{};
    int argument_count{};
    auto* arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
    if (arguments && argument_count >= 2 && std::wstring_view(arguments[1]) == L"--end-process-admin") {
        ProcessIdentity identity;
        const auto parse = [](const wchar_t* value, auto& number) {
            const auto digits = titan::utf8(value);
            const auto end = digits.data() + digits.size();
            const auto parsed = std::from_chars(digits.data(), end, number);
            return parsed.ec == std::errc{} && parsed.ptr == end && number != 0;
        };
        const bool valid = argument_count == 4 && parse(arguments[2], identity.pid) && parse(arguments[3], identity.creation);
        LocalFree(arguments);
        if (!valid) return ERROR_INVALID_PARAMETER;
        HANDLE token{};
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return static_cast<int>(GetLastError());
        TOKEN_ELEVATION elevation{};
        DWORD length{};
        const auto read = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &length);
        const auto token_error = read ? ERROR_SUCCESS : GetLastError();
        CloseHandle(token);
        if (!read) return static_cast<int>(token_error);
        if (!elevation.TokenIsElevated) return ERROR_ELEVATION_REQUIRED;
        return static_cast<int>(end_process_error(end_process(identity)));
    }
    if (arguments && argument_count == 4 && std::wstring_view(arguments[1]) == L"--stop-driver-service") {
        const std::wstring image(arguments[2]), service(arguments[3]);
        LocalFree(arguments);
        return static_cast<int>(request_driver_stop(image, service));
    }
    Dashboard application;
    for (int i = 1; arguments && i < argument_count; ++i) {
        const std::wstring_view argument(arguments[i]);
        if (argument == L"--open" && i + 1 < argument_count) {
            application.open(arguments[++i]);
            explicit_input = true;
        } else if (argument == L"--open-packets" && i + 1 < argument_count) {
            const std::filesystem::path path(arguments[++i]);
            std::uint32_t frame{};
            if (i + 2 < argument_count && std::wstring_view(arguments[i + 1]) == L"--decode-frame") {
                ++i;
                const auto number = titan::utf8(arguments[++i]);
                const auto last = number.data() + number.size();
                const auto parsed = std::from_chars(number.data(), last, frame);
                if (parsed.ec != std::errc{} || parsed.ptr != last) frame = 0;
            }
            application.open_packet_file(path, frame);
            explicit_input = true;
        } else if (argument == L"--live") {
            application.start_live();
            explicit_input = true;
        } else if (argument == L"--check-standard-user") {
            check_standard_user = true;
        } else if (argument == L"--activity") {
            application.show_activity();
        } else if (argument == L"--network-activity") {
            application.show_network_activity();
        } else if (argument == L"--trace-overview") {
            application.show_trace_overview();
        } else if (argument == L"--drivers") {
            application.show_drivers();
        } else if (argument == L"--inspect-driver" && i + 1 < argument_count) {
            application.inspect_driver(titan::utf8(arguments[++i]));
        } else if (argument == L"--disk") {
            application.show_disk();
        } else if (argument == L"--check-disk") {
            check_disk = true;
        } else if (argument == L"--check-drivers") {
            check_drivers = true;
        } else if (argument == L"--check-transfers") {
            check_transfers = true;
        } else if (argument == L"--check-process-detail") {
            check_detail = true;
        } else if (argument == L"--check-process-detail-transfers") {
            check_detail_transfers = true;
        } else if (argument == L"--check-driver-detail") {
            check_driver_detail = true;
        } else if (argument == L"--check-packet-file") {
            check_packet_file = true;
        } else if (argument == L"--check-packet-decryption") {
            check_packet_decryption = true;
        } else if (argument == L"--check-live-packets") {
            check_live_packets = true;
        } else if ((argument == L"--watch-pid" || argument == L"--check-watched" || argument == L"--inspect-pid" ||
                    argument == L"--inspect-wfp-pid" || argument == L"--wfp-duration") &&
                   i + 1 < argument_count) {
            unsigned number{};
            const auto value = titan::utf8(arguments[++i]);
            const auto result = std::from_chars(value.data(), value.data()+value.size(), number);
            if (result.ec == std::errc{} && result.ptr == value.data()+value.size() && number) {
                if (argument == L"--watch-pid") application.watch(number);
                else if (argument == L"--inspect-pid") application.inspect_process(number);
                else if (argument == L"--inspect-wfp-pid") live_packet_pid = number;
                else if (argument == L"--wfp-duration") live_packet_seconds = number >= 5 && number <= 120 ? number : 0;
                else check_watched = number;
            }
        } else if (argument == L"--check-performance") {
            check_performance = true;
        } else if (argument == L"--smoke-ms" && i + 1 < argument_count) {
            unsigned duration{};
            const auto value = titan::utf8(arguments[++i]);
            const auto result = std::from_chars(value.data(), value.data() + value.size(), duration);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size() && duration > 0) {
                smoke = std::chrono::milliseconds(std::min(duration, 30000U));
            }
        }
    }
    LocalFree(arguments);
    if (live_packet_pid) application.inspect_live_packets(live_packet_pid, static_cast<int>(live_packet_seconds));
    if (!explicit_input && !smoke.count()) application.start_live();
    if (check_standard_user) {
        HANDLE token{};
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return 8;
        TOKEN_ELEVATION elevation{};
        DWORD length{};
        const auto read = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &length);
        CloseHandle(token);
        if (!read || elevation.TokenIsElevated) return 8;
    }
    const auto result = run_native(instance, [&](HWND owner, ID3D11Device* device) {
        ImPlot::GetInputMap().Pan = ImGuiMouseButton_Middle;
        application.draw(owner, device);
    }, smoke);
    if (result == 0 && smoke.count() &&
        (!application.replay_succeeded() || (check_performance && !application.performance_ready()) ||
         application.ready_watches() < check_watched)) return 2;
    if (result == 0 && smoke.count() && check_disk) {
        const auto status = application.disk_check();
        if (status) return static_cast<int>(status);
    }
    if (result == 0 && smoke.count() && check_drivers && !application.drivers_ready()) return 3;
    if (result == 0 && smoke.count() && check_transfers && !application.watched_transfers_ready()) return 4;
    if (result == 0 && smoke.count() && check_detail && !application.process_detail_ready()) return 5;
    if (result == 0 && smoke.count() && check_detail_transfers && !application.process_detail_transfers_ready()) return 6;
    if (result == 0 && smoke.count() && check_driver_detail && !application.driver_detail_ready()) return 7;
    if (result == 0 && smoke.count() && check_packet_file && !application.packet_file_ready()) return 9;
    if (result == 0 && smoke.count() && check_packet_decryption && !application.packet_decryption_ready()) return 10;
    if (result == 0 && smoke.count() && check_live_packets && !application.live_packets_ready()) return 11;
    return result;
}
