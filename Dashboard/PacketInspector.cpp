#include <winsock2.h>
#include <ws2tcpip.h>

#include "Dashboard/PacketInspector.hpp"
#include "Dashboard/Native.hpp"
#include "Dashboard/PacketDecode.hpp"
#include "Dashboard/PacketFile.hpp"
#include "Dashboard/WfpCapture.hpp"
#include "Shared/Utf.hpp"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <optional>
#include <span>
#include <thread>
#include <vector>

namespace titan::dashboard {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t row_limit = 4096;
constexpr std::size_t preview_limit = 512;

using Bytes = std::span<const std::uint8_t>;

std::uint16_t be16(Bytes bytes, std::size_t index) {
    return static_cast<std::uint16_t>((bytes[index] << 8) | bytes[index + 1]);
}

std::string address(Bytes bytes, int family) {
    char text[INET6_ADDRSTRLEN]{};
    return InetNtopA(family, const_cast<std::uint8_t*>(bytes.data()), text, sizeof(text)) ? text : "";
}

std::string endpoint(Bytes bytes, bool ipv6, std::uint16_t port) {
    auto ip = address(bytes, ipv6 ? AF_INET6 : AF_INET);
    if (ip.empty()) return "Unavailable";
    if (ipv6) ip = "[" + ip + "]";
    return ip + ":" + std::to_string(port);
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

struct PacketRow {
    std::uint32_t frame{}, length{}, included{};
    double seconds{};
    Endpoints endpoints;
    std::vector<std::uint8_t> bytes;
    bool inbound{}, transport_header{};
};

std::optional<Bytes> payload(const PacketRow& row) {
    const Bytes data(row.bytes);
    if (!row.transport_header) return data;
    if (row.endpoints.protocol == "UDP") {
        return data.size() >= 8 ? std::optional(data.subspan(8)) : std::nullopt;
    }
    if (data.size() < 20) return std::nullopt;
    const auto size = static_cast<std::size_t>((data[12] >> 4) * 4);
    return size >= 20 && size <= data.size() ? std::optional(data.subspan(size)) : std::nullopt;
}

bool printable(std::uint8_t value) {
    return (value >= 32 && value < 127) || value == '\r' || value == '\n' || value == '\t';
}

std::string payload_text(Bytes bytes, bool single_line) {
    std::string text;
    text.reserve(bytes.size());
    for (const auto value : bytes) {
        if (value == '\r') continue;
        if (value == '\n' || value == '\t') text += single_line ? ' ' : static_cast<char>(value);
        else text += printable(value) ? static_cast<char>(value) : '.';
    }
    return text;
}

bool could_be_tls(Bytes bytes) {
    if (bytes.size() < 5 || bytes[0] < 20 || bytes[0] > 23 || bytes[1] != 3 || bytes[2] > 4) return false;
    const auto size = be16(bytes, 3);
    return size && size <= 18432;
}

std::string payload_label(const PacketRow& row) {
    const auto bytes = payload(row);
    if (!bytes) return "Header incomplete";
    if (bytes->empty()) return row.included ? "Transport control" : "No captured bytes";
    if (row.endpoints.protocol == "TCP" && could_be_tls(*bytes)) {
        return (*bytes)[0] == 23 ? "Possible TLS application data" : "Possible TLS control record";
    }
    const auto prefix = bytes->first(std::min<std::size_t>(bytes->size(), 96));
    if (std::ranges::count_if(prefix, printable) * 4 < static_cast<std::ptrdiff_t>(prefix.size()) * 3)
        return "Binary data";
    auto label = payload_text(prefix, true);
    if (prefix.size() < bytes->size()) label += "...";
    return label;
}

struct PacketView {
    std::deque<std::shared_ptr<const PacketRow>> rows;
    std::uint32_t frames{};
    std::uint64_t bytes{}, truncated{}, copy_failed{};
    WfpReadStatus wfp;
    std::string message;
};

void retain(PacketView& view, PacketRow row) {
    if (view.rows.size() == row_limit) view.rows.pop_front();
    view.rows.push_back(std::make_shared<const PacketRow>(std::move(row)));
}

void append_preview(PacketView& view, double seconds, std::uint32_t length, int link, Bytes bytes) {
    ++view.frames;
    view.bytes += bytes.size();
    const auto count = std::min(bytes.size(), preview_limit);
    retain(view, {view.frames, length, static_cast<std::uint32_t>(bytes.size()), seconds, describe(bytes, link),
                  {bytes.begin(), bytes.begin() + count}});
}

}

class PacketInspector::Impl {
public:
    ~Impl() { reset(); }

    void open(PacketTarget target, int initial_seconds) {
        reset();
        target_ = std::move(target);
        if (initial_seconds >= 5 && initial_seconds <= 120) {
            duration_ = initial_seconds;
            start_capture();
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

    bool live_has_payloads() const {
        const auto data = capture_view_.load();
        if (!target_ || !data || !selected_frame_ || selected_payload_.empty()) return false;
        const auto seen = [&](std::string_view protocol) {
            return std::ranges::any_of(data->rows, [&](const auto& row) {
                const auto bytes = payload(*row);
                return row->endpoints.protocol == protocol && bytes && !bytes->empty() &&
                    std::ranges::all_of(*bytes, printable);
            });
        };
        return seen("TCP") && seen("UDP");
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
            draw_capture_controls();
        } else if (!file_.empty()) {
            ImGui::TextWrapped("%s", utf8(file_.wstring()).c_str());
        }
        if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
        const auto data = capture_view_.load();
        if (data && !data->message.empty()) ImGui::TextWrapped("%s", data->message.c_str());
        if (data) {
            if (target_) {
                ImGui::Checkbox("Follow newest payload", &follow_);
                ImGui::SameLine();
                ImGui::Checkbox("Show transport control", &show_control_);
                if (follow_) {
                    const auto latest = std::find_if(data->rows.rbegin(), data->rows.rend(), [](const auto& entry) {
                        const auto bytes = payload(*entry);
                        return bytes && !bytes->empty();
                    });
                    if (latest != data->rows.rend() && selected_frame_ != *latest) select_frame(*latest);
                }
            }
            draw_packets(*data);
        }
        if (target_) draw_live_preview();
        else draw_decoder(owner);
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
        file_.clear();
        key_log_.clear();
        target_.reset();
        capture_view_.store({});
        decoded_.store({});
        frame_ = 1;
        notice_.clear();
        selected_frame_.reset();
        selected_preview_.clear();
        selected_payload_.clear();
        follow_ = true;
        show_control_ = true;
    }

    void start_capture() {
        decoder_ = {};
        capture_ = {};
        decoded_.store({});
        capture_view_.store({});
        selected_frame_.reset();
        selected_preview_.clear();
        selected_payload_.clear();
        frame_ = 0;
        follow_ = true;
        capture_started_ = Clock::now();
        notice_.clear();
        try {
            const auto target = target_->identity;
            const auto duration = std::chrono::seconds(duration_);
            capturing_.store(true);
            capture_ = std::jthread([this, target, duration](std::stop_token stop) {
                try {
                    collect(target, duration, stop);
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

    void collect(ProcessIdentity target, std::chrono::seconds duration, std::stop_token cancel) {
        PacketView view;
        const auto publish = [&] { capture_view_.store(std::make_shared<PacketView>(view)); };
        view.message = "Connecting to the TITAN WFP capture service...";
        publish();
        auto next_update = Clock::now();
        const auto update = [&] {
            const auto now = Clock::now();
            if (now >= next_update) {
                next_update = now + std::chrono::milliseconds(100);
                view.message = view.frames ? "Receiving WFP packet observations." :
                    "Waiting for a new TCP or UDP connection. Start a new connection in the selected process now.";
                publish();
            }
        };
        const auto receive = [&](const WfpPacket& packet) {
            const auto origin = view.wfp.qpc_origin;
            const auto ticks = packet.qpc >= origin ? static_cast<double>(packet.qpc - origin) :
                                                     -static_cast<double>(origin - packet.qpc);
            const auto seconds = ticks / static_cast<double>(view.wfp.qpc_frequency);
            const auto ipv6 = packet.ip_version == 6;
            Endpoints endpoints{packet.protocol == IPPROTO_TCP ? "TCP" : "UDP",
                                endpoint(packet.local, ipv6, packet.local_port),
                                endpoint(packet.remote, ipv6, packet.remote_port)};
            ++view.frames;
            view.bytes += packet.bytes.size();
            if (packet.copy_failed) ++view.copy_failed;
            else if (packet.bytes.size() < packet.indicated_bytes) ++view.truncated;
            retain(view, {view.frames, packet.indicated_bytes, static_cast<std::uint32_t>(packet.bytes.size()), seconds,
                          std::move(endpoints), {packet.bytes.begin(), packet.bytes.end()}, packet.inbound,
                          packet.transport_header});
            update();
        };
        const auto error = capture_wfp(target, duration, receive, [&](const WfpReadStatus& status) {
            view.wfp = status;
            update();
        }, cancel);
        if (error == ERROR_SUCCESS || error == ERROR_CANCELLED) view.message = "Capture ended.";
        else if (error == ERROR_FILE_NOT_FOUND || error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED)
            view.message = "WFP capture requires the TITAN service and a WFP-capable TitanMonitor driver.";
        else if (error == ERROR_ACCESS_DENIED)
            view.message = "Access denied. Start capture for a process in your own console session.";
        else if (error == ERROR_PIPE_BUSY)
            view.message = "Another packet capture is active.";
        else if (error == ERROR_PROCESS_ABORTED || error == ERROR_NOT_FOUND)
            view.message = "Capture ended because the selected process exited or changed.";
        else view.message = "WFP capture stopped. " + utf8(windows_error(error));
        publish();
    }

    void draw_capture_controls() {
        ImGui::TextDisabled("Start capture, then open a new connection in this process.");
        const bool running = capturing_.load();
        ImGui::BeginDisabled(running);
        ImGui::SetNextItemWidth(130);
        ImGui::SliderInt("Seconds", &duration_, 5, 120);
        ImGui::SameLine();
        if (ImGui::Button("Start WFP capture")) start_capture();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!running);
        if (ImGui::Button("Stop")) capture_.request_stop();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (running) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - capture_started_).count();
            ImGui::Text("Live  |  %lld s left", static_cast<long long>(std::max<std::int64_t>(0, duration_ - elapsed)));
        } else ImGui::TextDisabled("Observed bytes stay in this inspection session.");
    }

    void select_frame(const std::shared_ptr<const PacketRow>& row) {
        frame_ = row->frame;
        selected_frame_ = row;
        selected_preview_ = preview(row->bytes);
        const auto bytes = payload(*row);
        selected_payload_ = bytes ? payload_text(*bytes, false) : std::string{};
    }

    void draw_packets(const PacketView& view) {
        const auto live = target_.has_value();
        ImGui::Text("%u %s   |   %.1f KiB captured", view.frames, live ? "observations" : "packets",
                    static_cast<double>(view.bytes) / 1024.);
        if (live && view.wfp.qpc_frequency) {
            ImGui::SameLine();
            ImGui::TextDisabled("%llu dropped   |   %llu truncated   |   %llu byte-copy failures",
                static_cast<unsigned long long>(view.wfp.dropped), static_cast<unsigned long long>(view.truncated),
                static_cast<unsigned long long>(view.copy_failed));
        }
        if (view.frames > view.rows.size())
            ImGui::TextDisabled("Showing the last %zu packets read.", view.rows.size());
        const auto height = std::clamp(ImGui::GetContentRegionAvail().y * .45f, 115.f, 260.f);
        if (ImGui::BeginTable(live ? "WfpPacketsReadable" : "CapturedPackets", live ? 9 : 7,
                             ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                             ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(-1, height))) {
            ImGui::TableSetupColumn(live ? "Observation" : "Frame");
            ImGui::TableSetupColumn("Time (s)");
            ImGui::TableSetupColumn("Protocol");
            if (live) ImGui::TableSetupColumn("Direction");
            ImGui::TableSetupColumn(live ? "Local" : "Source");
            ImGui::TableSetupColumn(live ? "Remote" : "Destination");
            ImGui::TableSetupColumn(live ? "Indicated bytes" : "Wire size");
            ImGui::TableSetupColumn(live ? "Captured bytes" : "Saved");
            if (live) ImGui::TableSetupColumn("Payload preview", ImGuiTableColumnFlags_WidthStretch, 2.4f);
            ImGui::TableSetupScrollFreeze(0, 1);
            if (live && follow_) ImGui::SetScrollY(0.f);
            ImGui::TableHeadersRow();
            std::vector<std::size_t> filtered;
            if (live && !show_control_) {
                for (std::size_t i = 0; i < view.rows.size(); ++i) {
                    const auto bytes = payload(*view.rows[view.rows.size() - i - 1]);
                    if (!bytes || !bytes->empty()) filtered.push_back(i);
                }
            }
            const bool filter_controls = live && !show_control_;
            const auto visible = filter_controls ? filtered.size() : view.rows.size();
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(visible));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto index = filter_controls ? filtered[i] : static_cast<std::size_t>(i);
                const auto& entry = view.rows[live ? view.rows.size() - index - 1 : index];
                const auto& row = *entry;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(std::to_string(row.frame).c_str(), frame_ == row.frame,
                                      ImGuiSelectableFlags_SpanAllColumns)) {
                    if (live) follow_ = false;
                    select_frame(entry);
                }
                ImGui::TableNextColumn();
                if (std::isfinite(row.seconds)) ImGui::Text("%.6f", row.seconds);
                else ImGui::TextDisabled("Unavailable");
                ImGui::TableNextColumn(); ImGui::TextUnformatted(row.endpoints.protocol.c_str());
                if (live) {
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(row.inbound ? "Inbound" : "Outbound");
                }
                ImGui::TableNextColumn(); ImGui::TextUnformatted(row.endpoints.source.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(row.endpoints.destination.c_str());
                ImGui::TableNextColumn(); ImGui::Text("%u", row.length);
                ImGui::TableNextColumn(); ImGui::Text("%u", row.included);
                if (live && ImGui::TableNextColumn()) ImGui::TextUnformatted(payload_label(row).c_str());
            }
            ImGui::EndTable();
        }
    }

    void draw_live_preview() {
        if (!selected_frame_) {
            ImGui::TextDisabled("Select an observation to inspect it. Payloads appear here as they arrive.");
            return;
        }
        const auto& selected = *selected_frame_;
        ImGui::SeparatorText("Packet details");
        ImGui::Text("%s %s  |  %s  >  %s  |  #%u",
            selected.endpoints.protocol.c_str(), selected.inbound ? "inbound" : "outbound",
            (selected.inbound ? selected.endpoints.destination : selected.endpoints.source).c_str(),
            (selected.inbound ? selected.endpoints.source : selected.endpoints.destination).c_str(), selected.frame);
        if (!selected.included) {
            ImGui::TextDisabled("No bytes were captured for this observation.");
            return;
        }
        if (ImGui::BeginTabBar("WfpPacketDetail")) {
            if (ImGui::BeginTabItem("Payload text")) {
                const auto bytes = payload(selected);
                if (!bytes || bytes->empty()) ImGui::TextDisabled("This observation has no readable payload.");
                else {
                    ImGui::TextDisabled("%zu payload bytes. Binary characters are shown as dots.", bytes->size());
                    if (selected.endpoints.protocol == "TCP" && could_be_tls(*bytes))
                        ImGui::TextDisabled("Possible TLS record. This live view shows the captured bytes.");
                    if (ImGui::BeginChild("WfpPayloadText", ImVec2(-1, -1), ImGuiChildFlags_Borders)) {
                        ImGui::PushTextWrapPos(0.f);
                        ImGui::TextUnformatted(selected_payload_.c_str());
                        ImGui::PopTextWrapPos();
                    }
                    ImGui::EndChild();
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Raw bytes")) {
                ImGui::TextDisabled("Capture starts at the %s.",
                    selected.transport_header ? "transport header" : "transport payload");
                if (ImGui::BeginChild("WfpPacketBytes", ImVec2(-1, -1), ImGuiChildFlags_Borders,
                                      ImGuiWindowFlags_HorizontalScrollbar))
                    ImGui::TextUnformatted(selected_preview_.c_str());
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

    void draw_decoder(HWND owner) {
        if (file_.empty()) return;
        ImGui::SeparatorText("Frame and TLS");
        ImGui::BeginDisabled(decoding_.load());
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
        ImGui::BeginDisabled(!frame_);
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
                ImGui::TextUnformatted(selected_preview_.c_str());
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
    std::filesystem::path file_, key_log_;
    std::string notice_;
    int duration_{30};
    std::uint32_t frame_{1}, decoded_frame_{};
    std::shared_ptr<const PacketRow> selected_frame_;
    std::string selected_preview_, selected_payload_;
    Clock::time_point capture_started_{};
    bool follow_{true}, show_control_{true};
    std::atomic_bool capturing_{}, decoding_{};
    std::atomic<std::shared_ptr<const PacketView>> capture_view_;
    std::atomic<std::shared_ptr<const PacketDecodeResult>> decoded_;
    std::jthread capture_, decoder_;
};

PacketInspector::PacketInspector() : impl_(std::make_unique<Impl>()) {}
PacketInspector::~PacketInspector() = default;
void PacketInspector::open(PacketTarget target, int initial_seconds) { impl_->open(std::move(target), initial_seconds); }
void PacketInspector::open_file(std::filesystem::path file, std::uint32_t initial_frame) {
    impl_->open_file(std::move(file), initial_frame);
}
void PacketInspector::close() { impl_->close(); }
bool PacketInspector::file_has_frames() const { return impl_->file_has_frames(); }
bool PacketInspector::frame_has_authenticated_data() const { return impl_->frame_has_authenticated_data(); }
bool PacketInspector::live_has_payloads() const { return impl_->live_has_payloads(); }
bool PacketInspector::draw(HWND owner) { return impl_->draw(owner); }

}
