#pragma once
#include "Dashboard/Theme.hpp"
#include <windows.h>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace titan::dashboard {
struct WorkspaceStatus {
    std::string label{"No collector connected"};
    ui::Tone tone{ui::Tone::neutral};
    std::optional<double> age;
    std::uint64_t events{}, dropped{}, buffers_lost{};
    bool loss_known{}, recording{}, offline{}, view_only{};
    unsigned refresh_ms{500};
};
struct WorkspaceActions {
    std::function<void()> open_trace, connect, report_viewer;
    std::function<void(const std::string&)> search;
    std::function<void(int)> metric;
};
class Workspace {
public:
    explicit Workspace(bool report_viewer = false);
    void begin(HWND owner, int& page, const WorkspaceStatus&, const WorkspaceActions&);
    void end();
    void settings(HWND owner, bool view_only = false);
    bool dark() const { return dark_; }
    bool theme_changed();
    int saved_page() const { return saved_page_; }
    float inspector_width() const { return inspector_width_; }
    void inspector_width(float width);
    void save() const;
    const std::wstring& recordings_folder() const { return recordings_folder_; }
private:
    void palette(int& page, const WorkspaceActions&);
    void navigate(int& page, int destination);
    bool dark_{true}, collapsed_{}, changed_{true}, palette_requested_{}, focus_search_{};
    ui::Density density_{ui::Density::compact};
    float inspector_width_{340.f};
    int saved_page_{};
    std::array<char, 256> search_{}, command_{};
    WorkspaceStatus status_;
    std::wstring recordings_folder_;
    bool report_viewer_{};
};
}
