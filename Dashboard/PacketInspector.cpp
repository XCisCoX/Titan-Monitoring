#include <winsock2.h>
#include <ws2tcpip.h>

#include "Dashboard/PacketInspector.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/PacketCapture.hpp"
#include "Dashboard/PacketDecode.hpp"
#include "Dashboard/PacketFile.hpp"
#include "Dashboard/PacketFlows.hpp"
#include "Shared/Utf.hpp"

#include <imgui.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <optional>
#include <span>
#include <thread>
#include <vector>

namespace titan::dashboard {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t row_limit = 4096;
constexpr std::size_t preview_limit = 512;
constexpr std::uint64_t capture_limit = 64 * 1024 * 1024;
constexpr std::uint32_t snap_length = 262144;
constexpr std::string_view deny_packets = "len = 0";

using Bytes = std::span<const std::uint8_t>;

std::uint16_t be16(Bytes bytes, std::size_t index) {
    return static_cast<std::uint16_t>((bytes[index] << 8) | bytes[index + 1]);
}

std::string address(Bytes bytes, int family) {
    char text[INET6_ADDRSTRLEN]{};
    return InetNtopA(family, const_cast<std::uint8_t*>(bytes.data()), text, sizeof(text)) ? text : "";
}

struct Endpoints {
    std::string protocol, source, destination;
};

Endpoints describe(Bytes data, int link) {
    std::size_t offset{};
    if (link == 1) {
        if (data.size() < 14) return {};
        auto protocol = be16(data, 12);
        offset = 14;
        for (int tag = 0; tag < 2 && (protocol == 0x8100 || protocol == 0x88a8); ++tag) {
            if (data.size() < offset + 4) return {};
            protocol = be16(data, offset + 2);
            offset += 4;
        }
        if (protocol != 0x0800 && protocol != 0x86dd) return {};
    } else if (link == 0 || link == 108) {
        offset = 4;
    } else if (link != 12 && link != 101 && link != 228 && link != 229) {
        return {};
    }
    if (data.size() <= offset) return {};
    const auto ip = data.subspan(offset);
    Endpoints result;
    std::uint8_t protocol{};
    std::size_t transport{};
    bool ports_present{true};
    switch (ip[0] >> 4) {
    case 4:
        if (ip.size() < 20) return {};
        result = {"IPv4", address(ip.subspan(12, 4), AF_INET), address(ip.subspan(16, 4), AF_INET)};
        protocol = ip[9];
        transport = (ip[0] & 15u) * 4u;
        ports_present = transport >= 20 && (be16(ip, 6) & 0x1fff) == 0;
        break;
    case 6:
        if (ip.size() < 40) return {};
        result = {"IPv6", address(ip.subspan(8, 16), AF_INET6), address(ip.subspan(24, 16), AF_INET6)};
        protocol = ip[6];
        transport = 40;
        break;
    default: return {};
    }
    if ((protocol == 6 || protocol == 17) && ports_present && ip.size() >= transport + 4) {
        if (ip[0] >> 4 == 6) {
            result.source = "[" + result.source + "]";
            result.destination = "[" + result.destination + "]";
        }
        result.protocol = protocol == 6 ? "TCP" : "UDP";
        result.source += ":" + std::to_string(be16(ip, transport));
        result.destination += ":" + std::to_string(be16(ip, transport + 2));
    }
    return result;
}

std::string preview(Bytes data) {
    std::string text;
    text.reserve(data.size() * 4 + 128);
    for (std::size_t offset = 0; offset < data.size(); offset += 16) {
        char number[16]{};
        std::snprintf(number, sizeof(number), "%04X  ", static_cast<unsigned>(offset));
        text += number;
        const auto count = std::min<std::size_t>(16, data.size() - offset);
        for (std::size_t i = 0; i < count; ++i) {
            std::snprintf(number, sizeof(number), "%02X ", static_cast<unsigned>(data[offset + i]));
            text += number;
        }
        text.append(3 * (16 - count), ' ');
        text += "  ";
        for (const auto byte : data.subspan(offset, count))
            text += byte >= 32 && byte < 127 ? static_cast<char>(byte) : '.';
        text += '\n';
    }
    return text;
}

std::filesystem::path temporary_capture() {
    PWSTR local{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) return {};
    const std::filesystem::path directory = std::filesystem::path(local) / L"TITAN" / L"PacketCaptures";
    CoTaskMemFree(local);
    std::filesystem::create_directories(directory);
    GUID id{};
    wchar_t text[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text, std::size(text))) return {};
    return directory / (std::wstring(text) + L".pcap");
}

class PcapWriter {
public:
    explicit PcapWriter(const std::filesystem::path& path) : file_(path, std::ios::binary | std::ios::trunc) {}
    bool good() const { return file_.good(); }
    bool finish() { file_.close(); return file_.good(); }
    bool append(const Packet& packet) {
        if (packet.unix_microseconds < 0 || packet.bytes.empty() ||
            packet.bytes.size() > snap_length || packet.bytes.size() > packet.wire_length ||
            packet.unix_microseconds / 1'000'000 > UINT32_MAX || packet.link_type < 0) return false;
        if (!header_) {
            const auto link_type = packet.link_type == 12 ? 101 : packet.link_type;
            write(std::array<std::uint32_t, 6>{0xa1b2c3d4, 0x00040002, 0, 0, snap_length,
                                             static_cast<std::uint32_t>(link_type)});
            header_ = true;
        }
        write(std::array<std::uint32_t, 4>{static_cast<std::uint32_t>(packet.unix_microseconds / 1'000'000),
                                         static_cast<std::uint32_t>(packet.unix_microseconds % 1'000'000),
                                         static_cast<std::uint32_t>(packet.bytes.size()), packet.wire_length});
        file_.write(reinterpret_cast<const char*>(packet.bytes.data()), static_cast<std::streamsize>(packet.bytes.size()));
        return file_.good();
    }
private:
    template<std::size_t size>
    void write(const std::array<std::uint32_t, size>& header) {
        file_.write(reinterpret_cast<const char*>(header.data()), sizeof(header));
    }
    std::ofstream file_;
    bool header_{};
};

struct PacketRow {
    std::uint32_t frame{}, length{}, included{};
    double seconds{};
    Endpoints endpoints;
    std::vector<std::uint8_t> bytes;
};

struct PacketView {
    std::deque<PacketRow> rows;
    std::uint32_t frames{};
    std::uint64_t bytes{};
    std::size_t flows{};
    PacketCaptureStats stats;
    std::string message;
};

struct Adapters {
    std::vector<PacketAdapter> items;
    std::string error;
};

void append_preview(PacketView& view, double seconds, std::uint32_t length, int link, Bytes bytes) {
    ++view.frames;
    view.bytes += bytes.size() + 16;
    if (view.rows.size() == row_limit) view.rows.pop_front();
    const auto count = std::min(bytes.size(), preview_limit);
    view.rows.push_back({view.frames, length, static_cast<std::uint32_t>(bytes.size()), seconds,
                         describe(bytes, link), {bytes.begin(), bytes.begin() + count}});
}

}

class PacketInspector::Impl {
public:
    ~Impl() { reset(); }

    void open(PacketTarget target) {
        reset();
        target_ = std::move(target);
        try {
            enumerator_ = std::jthread([this] {
                auto result = std::make_shared<Adapters>();
                try {
                    result->error = enumerate_packet_adapters(result->items);
                } catch (const std::exception& e) {
                    result->error = e.what();
                }
                adapters_.store(std::move(result));
            });
        } catch (const std::exception& e) {
            notice_ = e.what();
        }
    }

    void open_file(std::filesystem::path file, std::uint32_t initial_frame) {
        reset();
        file_ = std::move(file);
        try {
            capture_ = std::jthread([this, path = file_](std::stop_token stop) { import_capture(path, stop); });
        } catch (const std::exception& e) {
            notice_ = e.what();
        }
        if (initial_frame) {
            frame_ = initial_frame;
            decode();
        }
    }

    bool file_has_frames() const {
        const auto view = capture_view_.load();
        return !target_ && view && view->frames;
    }

    bool frame_has_authenticated_data() const {
        const auto result = decoded_.load();
        return result && result->authenticated_records && result->application_bytes;
    }

    void close() { reset(); }

    bool draw(HWND owner) {
        if (ImGui::Button("Back")) {
            reset();
            return false;
        }
        ImGui::Spacing();
        ImGui::SeparatorText("Packet inspection");
        if (target_) {
            ImGui::Text("%s   |   PID %lu", target_->label.c_str(), static_cast<unsigned long>(target_->identity.pid));
            draw_capture_controls(owner);
        } else if (!file_.empty()) {
            ImGui::TextWrapped("%s", utf8(file_.wstring()).c_str());
        }
        if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
        const auto data = capture_view_.load();
        if (data && !data->message.empty()) ImGui::TextWrapped("%s", data->message.c_str());
        if (data) draw_packets(*data);
        draw_decoder(owner, data.get());
        return true;
    }

private:
    void import_capture(const std::filesystem::path& path, std::stop_token stop) {
        auto view = std::make_shared<PacketView>();
        try {
            const auto status = read_packet_file(path, [&](const PacketFileFrame& frame) {
                append_preview(*view, frame.seconds, frame.wire_length, frame.link_type, frame.bytes);
                return true;
            }, {}, stop);
            if (status == PacketReadStatus::limited) {
                view->message = "Packet preview limited to the first 64 MiB of the file.";
            } else if (status == PacketReadStatus::malformed) {
                view->message = "Native preview could not read the entire capture.";
            } else if (status == PacketReadStatus::unreadable) {
                view->message = "The selected capture could not be opened.";
            }
        } catch (const std::exception& e) {
            view->message = e.what();
        }
        if (!stop.stop_requested()) capture_view_.store(std::move(view));
    }

    void reset() {
        decoder_ = {};
        capture_ = {};
        enumerator_ = {};
        if (!temporary_.empty()) {
            std::error_code error;
            std::filesystem::remove(temporary_, error);
        }
        temporary_.clear();
        file_.clear();
        key_log_.clear();
        target_.reset();
        adapters_.store({});
        capture_view_.store({});
        decoded_.store({});
        include_bytes_ = false;
        frame_ = 1;
        adapter_ = 0;
        notice_.clear();
        selected_frame_.reset();
    }

    void start_capture(const PacketAdapter& adapter) {
        decoder_ = {};
        capture_ = {};
        decoded_.store({});
        capture_view_.store({});
        selected_frame_.reset();
        frame_ = 1;
        try {
            if (!temporary_.empty()) std::filesystem::remove(temporary_);
            temporary_ = temporary_capture();
            if (temporary_.empty()) { notice_ = "Could not create a private capture path."; return; }
            notice_.clear();
            file_ = temporary_;
            const auto pid = target_->identity;
            const auto name = adapter.name;
            const auto path = temporary_;
            const auto duration = std::chrono::seconds(duration_);
            capturing_.store(true);
            capture_ = std::jthread([this, pid, name, path, duration](std::stop_token stop) {
                try {
                    collect(pid, name, path, duration, stop);
                } catch (const std::exception& e) {
                    auto failure = std::make_shared<PacketView>();
                    failure->message = std::string("Capture failed. ") + e.what();
                    capture_view_.store(std::move(failure));
                }
                capturing_.store(false);
            });
        } catch (const std::exception& e) {
            capturing_.store(false);
            notice_ = e.what();
        }
    }

    void collect(ProcessIdentity target, std::string adapter, const std::filesystem::path& path,
                 std::chrono::seconds duration, std::stop_token cancel) {
        PacketView view;
        const auto publish = [&] { capture_view_.store(std::make_shared<PacketView>(view)); };
        auto flows = packet_flow_filter(target);
        if (flows.status != PacketFlowStatus::ready && flows.status != PacketFlowStatus::no_flows) {
            view.message = "Packet capture denied or unavailable. " + utf8(windows_error(flows.error));
            publish();
            return;
        }
        view.flows = flows.tcp_flows;
        auto current_filter = flows.bpf.empty() ? std::string(deny_packets) : flows.bpf;
        view.message = flows.bpf.empty() ? "Waiting for a TCP flow owned by this process." : "Capturing matching TCP packets.";
        PcapWriter file(path);
        if (!file.good()) { view.message = "Could not write the packet capture."; publish(); return; }
        std::stop_source done;
        const std::stop_callback stop_capture(cancel, [&] { done.request_stop(); });
        const auto start = Clock::now();
        auto next_check = start;
        auto next_update = start;
        std::int64_t first{};
        bool write_failed{};
        const auto write_packet = [&](const Packet& packet) {
            if (done.stop_requested()) return;
            if (view.bytes + packet.bytes.size() + 16 > capture_limit) {
                view.message = "Capture stopped at the 64 MiB limit.";
                done.request_stop();
                return;
            }
            if (!file.append(packet)) {
                view.message = "Could not write a packet to the capture file.";
                write_failed = true;
                done.request_stop();
                return;
            }
            if (!view.frames) first = packet.unix_microseconds;
            append_preview(view, static_cast<double>(packet.unix_microseconds - first) / 1'000'000.,
                           packet.wire_length, packet.link_type, packet.bytes);
        };
        const auto update = [&]() -> std::optional<std::string> {
            const auto now = Clock::now();
            if (now >= start + duration) {
                view.message = "Capture duration reached.";
                done.request_stop();
                return std::string{};
            }
            if (now < next_check) return {};
            next_check = now + std::chrono::milliseconds(200);
            flows = packet_flow_filter(target);
            if (flows.status != PacketFlowStatus::ready && flows.status != PacketFlowStatus::no_flows) {
                view.message = "Capture stopped because the process or its ownership could no longer be verified. " +
                               utf8(windows_error(flows.error));
                done.request_stop();
                return std::string{};
            }
            view.flows = flows.tcp_flows;
            auto filter = flows.bpf.empty() ? std::string(deny_packets) : std::move(flows.bpf);
            if (now >= next_update) {
                next_update = now + std::chrono::milliseconds(400);
                view.message = view.flows ? "Capturing matching TCP packets." : "Waiting for a TCP flow owned by this process.";
                publish();
            }
            if (filter == current_filter) return {};
            current_filter = filter;
            return filter;
        };
        publish();
        auto error = capture_packets({std::move(adapter), current_filter, snap_length, true},
                                     write_packet, done.get_token(), view.stats, update);
        const auto closed = file.finish();
        if (!error.empty()) view.message = std::move(error);
        else if (!closed || write_failed) view.message = "Writing the packet capture failed. The file may be incomplete.";
        else if (cancel.stop_requested()) view.message = "Capture stopped.";
        if (!view.frames) view.message += " No matching packets were saved.";
        publish();
    }

    void draw_capture_controls(HWND owner) {
        const auto adapters = adapters_.load();
        if (!adapters) {
            if (notice_.empty()) ImGui::TextDisabled("Checking capture interfaces...");
            return;
        }
        if (!adapters->error.empty()) {
            ImGui::TextWrapped("%s", adapters->error.c_str());
            return;
        }
        if (adapters->items.empty()) { ImGui::TextDisabled("No capture interfaces are available."); return; }
        const bool running = capturing_.load();
        ImGui::BeginDisabled(running);
        ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, 440.f));
        const auto& active = adapters->items[adapter_];
        if (ImGui::BeginCombo("Interface", active.description.empty() ? active.name.c_str() : active.description.c_str())) {
            for (std::size_t index = 0; index < adapters->items.size(); ++index) {
                ImGui::PushID(static_cast<int>(index));
                const auto& option = adapters->items[index];
                if (ImGui::Selectable(option.description.empty() ? option.name.c_str() : option.description.c_str(), index == adapter_))
                    adapter_ = index;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SetNextItemWidth(130);
        ImGui::SliderInt("Seconds", &duration_, 5, 120);
        ImGui::Checkbox("Capture full packet bytes", &include_bytes_);
        ImGui::TextDisabled("Observed TCP flows on this interface. Short-lived connections can be missed.");
        ImGui::BeginDisabled(!include_bytes_);
        if (ImGui::Button("Start capture")) start_capture(adapters->items[adapter_]);
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!running);
        if (ImGui::Button("Stop")) capture_.request_stop();
        ImGui::EndDisabled();
        ImGui::SameLine();
        const auto data = capture_view_.load();
        ImGui::BeginDisabled(running || !data || !data->frames);
        if (ImGui::Button("Save PCAP...")) {
            if (const auto path = choose_file(owner, FileDialog::save_packet)) {
                std::error_code error;
                const auto saved = std::filesystem::copy_file(temporary_, *path,
                    std::filesystem::copy_options::overwrite_existing, error);
                notice_ = saved ? "Packet capture saved." : "Could not save the selected capture file.";
            }
        }
        ImGui::EndDisabled();
    }

    void draw_packets(const PacketView& view) {
        ImGui::Text("%u packets   |   %.1f KiB", view.frames, static_cast<double>(view.bytes) / 1024.);
        if (target_) {
            ImGui::SameLine();
            ImGui::TextDisabled("%zu verified TCP flows", view.flows);
        }
        if (target_ && !capturing_.load()) {
            if (view.stats.dropped) ImGui::TextDisabled("%u capture drops", *view.stats.dropped);
            if (view.stats.interface_dropped) ImGui::TextDisabled("%u interface drops", *view.stats.interface_dropped);
            if (view.stats.truncated) ImGui::TextDisabled("%llu truncated packets",
                static_cast<unsigned long long>(view.stats.truncated));
            if (!view.stats.warning.empty()) ImGui::TextWrapped("%s", view.stats.warning.c_str());
        }
        if (view.frames > view.rows.size())
            ImGui::TextDisabled("Showing the last %zu packets read.", view.rows.size());
        const auto height = std::clamp(ImGui::GetContentRegionAvail().y * .45f, 115.f, 260.f);
        if (ImGui::BeginTable("CapturedPackets", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                             ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(-1, height))) {
            for (const auto* name : {"Frame", "Time (s)", "Protocol", "Source", "Destination", "Wire size", "Saved"})
                ImGui::TableSetupColumn(name);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(view.rows.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& row = view.rows[i];
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(std::to_string(row.frame).c_str(), frame_ == row.frame,
                                      ImGuiSelectableFlags_SpanAllColumns)) {
                    frame_ = row.frame;
                    selected_frame_ = row;
                }
                ImGui::TableNextColumn();
                if (std::isfinite(row.seconds)) ImGui::Text("%.6f", row.seconds);
                else ImGui::TextDisabled("Unavailable");
                ImGui::TableNextColumn(); ImGui::TextUnformatted(row.endpoints.protocol.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(row.endpoints.source.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(row.endpoints.destination.c_str());
                ImGui::TableNextColumn(); ImGui::Text("%u", row.length);
                ImGui::TableNextColumn(); ImGui::Text("%u", row.included);
            }
            ImGui::EndTable();
        }
    }

    void draw_decoder(HWND owner, const PacketView* view) {
        if (file_.empty() || (target_ && (!view || !view->frames))) return;
        ImGui::SeparatorText("Frame and TLS");
        ImGui::BeginDisabled(capturing_.load() || decoding_.load());
        ImGui::SetNextItemWidth(110);
        ImGui::InputScalar("Frame", ImGuiDataType_U32, &frame_);
        ImGui::SameLine();
        if (ImGui::Button("Choose TLS key log...")) {
            if (const auto key = choose_file(owner, FileDialog::tls_key_log)) key_log_ = *key;
        }
        if (!key_log_.empty()) {
            ImGui::SameLine(); ImGui::TextUnformatted(utf8(key_log_.filename().wstring()).c_str());
            ImGui::SameLine(); if (ImGui::SmallButton("Clear keys")) { key_log_.clear(); decoded_.store({}); }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!frame_ || (target_ && view && frame_ > view->frames));
        if (ImGui::Button("Decode frame")) decode();
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::TextDisabled("AES-GCM TLS needs the connection handshake and an app key log or embedded session keys.");
        if (decoding_.load()) ImGui::TextDisabled("Decoding...");
        const auto decoded = decoded_.load();
        if (ImGui::BeginChild("PacketDecodeOutput", ImVec2(-1, -1), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
            if (decoded && decoded_frame_ == frame_) {
                if (!decoded->text.empty()) ImGui::TextUnformatted(decoded->text.c_str());
                if (!decoded->diagnostic.empty()) ImGui::TextWrapped("%s", decoded->diagnostic.c_str());
                if (decoded->truncated) ImGui::TextDisabled("Decoder output shortened.");
            } else if (selected_frame_ && selected_frame_->frame == frame_) {
                const auto bytes = preview(selected_frame_->bytes);
                ImGui::TextUnformatted(bytes.c_str());
                if (selected_frame_->included > selected_frame_->bytes.size())
                    ImGui::TextDisabled("Preview limited to the first %zu bytes.", preview_limit);
            }
        }
        ImGui::EndChild();
    }

    void decode() {
        try {
            decoder_ = {};
            decoded_.store({});
            decoded_frame_ = frame_;
            decoding_.store(true);
            decoder_ = std::jthread([this, file = file_, keys = key_log_, frame = frame_](std::stop_token stop) {
                try {
                    decoded_.store(std::make_shared<PacketDecodeResult>(decode_packet(file, frame, keys, stop)));
                } catch (...) {
                    decoded_.store({});
                }
                decoding_.store(false);
            });
        } catch (const std::exception& e) {
            decoding_.store(false);
            notice_ = e.what();
        }
    }

    std::optional<PacketTarget> target_;
    std::filesystem::path temporary_, file_, key_log_;
    std::string notice_;
    std::size_t adapter_{};
    int duration_{30};
    bool include_bytes_{};
    std::uint32_t frame_{1}, decoded_frame_{};
    std::optional<PacketRow> selected_frame_;
    std::atomic_bool capturing_{}, decoding_{};
    std::atomic<std::shared_ptr<const PacketView>> capture_view_;
    std::atomic<std::shared_ptr<const Adapters>> adapters_;
    std::atomic<std::shared_ptr<const PacketDecodeResult>> decoded_;
    std::jthread enumerator_, capture_, decoder_;
};

PacketInspector::PacketInspector() : impl_(std::make_unique<Impl>()) {}
PacketInspector::~PacketInspector() = default;
void PacketInspector::open(PacketTarget target) { impl_->open(std::move(target)); }
void PacketInspector::open_file(std::filesystem::path file, std::uint32_t initial_frame) {
    impl_->open_file(std::move(file), initial_frame);
}
void PacketInspector::close() { impl_->close(); }
bool PacketInspector::file_has_frames() const { return impl_->file_has_frames(); }
bool PacketInspector::frame_has_authenticated_data() const { return impl_->frame_has_authenticated_data(); }
bool PacketInspector::draw(HWND owner) { return impl_->draw(owner); }

}
