#include "Dashboard/Workspace.hpp"
#include "Dashboard/Native.hpp"
#include "Shared/Utf.hpp"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace titan::dashboard {
namespace {
constexpr std::array titles{"Overview", "Processes", "Network", "Live timeline", "Kernel drivers", "Diagnostics", "Settings"};
std::filesystem::path preferences_path(bool report_viewer) {
    wchar_t local[32768]{};
    const auto count = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
    if (!count || count >= 32768) return {};
    return std::filesystem::path(local) / L"TitanObservatory" / (report_viewer ? L"workspace-viewer.ini" : L"workspace.ini");
}
const char* short_state_label(const std::string& label) {
    if (label == "Live collector") return "Live";
    if (label == "Recording loaded") return "Recording";
    if (label == "Reading recording") return "Loading";
    if (label == "Collector error") return "Error";
    if (label == "Snapshot stale") return "Stale";
    if (label == "Collection stopped") return "Stopped";
    if (label == "Connecting collector") return "Connecting";
    return "Offline";
}
bool contains(std::string_view text, std::string_view query) {
    return std::search(text.begin(), text.end(), query.begin(), query.end(), [](unsigned char a, unsigned char b) {
        return std::tolower(a) == std::tolower(b);
    }) != text.end();
}
void icon(int kind, ImVec2 p, float size, ImU32 color) {
    auto* draw = ImGui::GetWindowDrawList();
    const auto point = [&](float x,float y) { return ImVec2{p.x+x*size,p.y+y*size}; };
    const auto line = [&](float x,float y,float a,float b) { draw->AddLine(point(x,y),point(a,b),color,1.5f); };
    if (kind == 0) {
        line(.05f,.75f,.25f,.75f);line(.25f,.75f,.4f,.2f);line(.4f,.2f,.6f,.9f);line(.6f,.9f,.76f,.45f);line(.76f,.45f,.95f,.45f);
    } else if (kind == 1) {
        for(int i=0;i<3;++i){const float y=.15f+i*.32f;draw->AddRect(point(.05f,y),point(.25f,y+.17f),color,1);line(.4f,y+.08f,.95f,y+.08f);}
    } else if (kind == 2) {
        line(.1f,.3f,.9f,.3f);line(.65f,.08f,.9f,.3f);line(.65f,.52f,.9f,.3f);
        line(.1f,.75f,.9f,.75f);line(.1f,.75f,.35f,.53f);line(.1f,.75f,.35f,.97f);
    } else if (kind == 3) {
        line(.12f,.1f,.12f,.9f);line(.12f,.9f,.95f,.9f);line(.27f,.6f,.48f,.6f);line(.48f,.6f,.48f,.3f);line(.48f,.3f,.85f,.3f);
    } else if (kind == 4) {
        draw->AddRect(point(.2f,.2f),point(.8f,.8f),color,2);
        for(int i=0;i<3;++i){const float a=.3f+i*.2f;line(a,0,a,.2f);line(a,.8f,a,1);line(0,a,.2f,a);line(.8f,a,1,a);}
    } else if (kind == 5) {
        draw->AddCircle(point(.5f,.5f),size*.43f,color,16,1.5f);line(.5f,.25f,.5f,.57f);draw->AddCircleFilled(point(.5f,.75f),size*.05f,color);
    } else {draw->AddCircle(point(.5f,.5f),size*.37f,color,12,1.5f);draw->AddCircle(point(.5f,.5f),size*.13f,color,12,1.5f);}
}
}
Workspace::Workspace(bool report_viewer) : report_viewer_(report_viewer) {
    recordings_folder_ = default_recordings_folder();
    std::ifstream input(preferences_path(report_viewer_));
    if (report_viewer_ && !input) { input.clear(); input.open(preferences_path(false)); }
    std::string key;
    double value{};
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        if (!(row >> key)) continue;
        if (key == "recordings_folder") {
            std::string path;
            if (row >> std::quoted(path); !path.empty()) {
                try { recordings_folder_ = std::filesystem::path(std::u8string(path.begin(), path.end())).wstring(); }
                catch (const std::filesystem::filesystem_error&) {}
            }
            continue;
        }
        if (!(row >> value)) continue;
        if (!std::isfinite(value)) continue;
        if (key == "dark") dark_ = value != 0;
        else if (key == "density") density_ = static_cast<ui::Density>(static_cast<int>(std::clamp(value,0.,2.)));
        else if (key == "collapsed") collapsed_ = value != 0;
        else if (key == "inspector") inspector_width_ = static_cast<float>(std::clamp(value,260.,640.));
        else if (key == "page") saved_page_ = static_cast<int>(std::clamp(value,0.,6.));
    }
}
void Workspace::save() const {
    const auto path = preferences_path(report_viewer_);
    if (path.empty()) return;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(),error);
    if (error) return;
    std::ofstream output(path);
    output << "dark " << dark_ << "\ndensity " << static_cast<int>(density_) << "\ncollapsed " << collapsed_
           << "\ninspector " << inspector_width_ << "\npage " << saved_page_
           << "\nrecordings_folder " << std::quoted(utf8(recordings_folder_)) << '\n';
}
bool Workspace::theme_changed() { const bool changed=changed_;if(changed)ui::set_density(density_);changed_=false;return changed; }
void Workspace::inspector_width(float width) { inspector_width_=std::clamp(width,260.f,640.f);save(); }
void Workspace::navigate(int& page, int destination) { page=destination;saved_page_=destination;save(); }

void Workspace::begin(HWND, int& page, const WorkspaceStatus& status, const WorkspaceActions& actions) {
    if (changed_) ui::set_density(density_);
    auto& io=ImGui::GetIO();
    if (ImGui::Shortcut(ImGuiMod_Ctrl|ImGuiKey_K,ImGuiInputFlags_RouteGlobal)) palette_requested_=true;
    if (ImGui::Shortcut(ImGuiMod_Ctrl|ImGuiKey_F,ImGuiInputFlags_RouteGlobal)) focus_search_=true;
    if (ImGui::Shortcut(ImGuiMod_Ctrl|ImGuiKey_O,ImGuiInputFlags_RouteGlobal) && actions.open_trace) actions.open_trace();
    constexpr std::array keys{ImGuiKey_1,ImGuiKey_2,ImGuiKey_3,ImGuiKey_4,ImGuiKey_5};
    for (int i=0;i<5;++i) if(ImGui::Shortcut(ImGuiMod_Ctrl|keys[i],ImGuiInputFlags_RouteGlobal)) navigate(page,i);
    const auto* viewport=ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
    ImGui::Begin("##TITANWorkspace",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_NoMove|
        ImGuiWindowFlags_NoSavedSettings|ImGuiWindowFlags_NoDocking|ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar();
    const auto scale=ui::scale();
    const auto& c=ui::colors();
    ImGui::PushStyleColor(ImGuiCol_ChildBg,c.background);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{20*scale,14*scale});
    ImGui::BeginChild("##workspace-header",{0,76*scale},ImGuiChildFlags_AlwaysUseWindowPadding,ImGuiWindowFlags_NoScrollbar);
    const auto header_pos=ImGui::GetWindowPos();
    ui::canvas_skin(header_pos,{header_pos.x+ImGui::GetWindowWidth(),header_pos.y+76*scale});
    const auto mark=ImGui::GetCursorScreenPos();
    ui::brand_glow({mark.x+22*scale,mark.y+22*scale},40*scale,.14f+.05f*ui::pulse());
    ui::brand_mark(44*scale);
    ImGui::SameLine(0,10*scale);
    {
        ImGui::BeginGroup();
        ui::display_text("T I T A N",26.f);
        ImGui::TextColored(c.secondary,"M O N I T O R");
        ImGui::EndGroup();
    }
    if(ImGui::GetContentRegionAvail().x>760*scale){
        ImGui::SameLine(0,20*scale);
        const auto divider=ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine({divider.x,divider.y+5*scale},{divider.x,divider.y+27*scale},
            ImGui::ColorConvertFloat4ToU32(c.border),1.f*scale);
        ImGui::SameLine(0,20*scale);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(c.accent,status.view_only ? "REPORT VIEWER" : "SYSTEM OBSERVABILITY");
    }
    const float search_width=260*scale;
    const float commands_width=ImGui::CalcTextSize("Commands").x+2.f*ImGui::GetStyle().FramePadding.x;
    const float hint_width=ImGui::CalcTextSize("Ctrl K").x+12*scale;
    const float state_width=14*scale+ImGui::CalcTextSize("Connecting").x+10*scale;
    const float toolbar_width=search_width+commands_width+hint_width+state_width+3.f*ImGui::GetStyle().ItemSpacing.x;
    const bool compact_header=ImGui::GetContentRegionAvail().x<toolbar_width+40*scale;
    const bool show_state=!compact_header;
    ImGui::SameLine(ImGui::GetWindowWidth()-(compact_header?commands_width:toolbar_width)-14*scale);
    if (show_state) {
        const auto tone=status.tone==ui::Tone::success?c.success:status.tone==ui::Tone::warning?c.warning:
            status.tone==ui::Tone::critical?c.critical:c.secondary;
        ui::live_dot(tone,status.tone==ui::Tone::success||status.tone==ui::Tone::info);
        ImGui::SameLine(0,6*scale);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s",short_state_label(status.label));
        ImGui::SameLine(0,12*scale);
    } else if(focus_search_){palette_requested_=true;focus_search_=false;}
    if (compact_header) {
        ImGui::SetNextItemWidth(-1);
        if(ImGui::Button("Commands",{-1,0}))palette_requested_=true;
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Find a destination or action  Ctrl+K");
    } else {
        ImGui::SetNextItemWidth(search_width);
        if(focus_search_){ImGui::SetKeyboardFocusHere();focus_search_=false;}
        if(ImGui::InputTextWithHint("##global-search","Search processes or PID",search_.data(),search_.size(),ImGuiInputTextFlags_EnterReturnsTrue)) {
            if(actions.search)actions.search(search_.data());navigate(page,1);
        }
        if(ImGui::IsItemHovered()&&!ImGui::IsItemActive())ImGui::SetTooltip("Search the Process workspace by name, role or PID  Ctrl+F");
        ImGui::SameLine();
        if(ImGui::Button("Commands"))palette_requested_=true;
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Find a destination or action");
        ImGui::SameLine(0,8*scale);
        ui::keycap("Ctrl K");
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Open the command palette");
    }
    // A thin brand rule separates identity from content; the gradient fades
    // out so it reads as an accent, not a separator bar.
    const auto header_bottom=ImGui::GetWindowPos().y+76*scale;
    auto* header_draw=ImGui::GetWindowDrawList();
    header_draw->AddLine({ImGui::GetWindowPos().x,header_bottom-1.f},
        {ImGui::GetWindowPos().x+ImGui::GetWindowWidth(),header_bottom-1.f},
        ImGui::ColorConvertFloat4ToU32(c.border));
    header_draw->AddLine({header_pos.x,header_pos.y+1},{header_pos.x+ImGui::GetWindowWidth(),header_pos.y+1},
        ImGui::GetColorU32(ImVec4{c.accent.x,c.accent.y,c.accent.z,.25f}),4*scale);
    header_draw->AddRectFilledMultiColor({header_pos.x,header_bottom-2*scale},
        {header_pos.x+ImGui::GetWindowWidth(),header_bottom},
        ImGui::GetColorU32(c.brand_low),ImGui::GetColorU32(ImVec4{c.accent.x,c.accent.y,c.accent.z,.08f}),
        ImGui::GetColorU32(ImVec4{c.accent.x,c.accent.y,c.accent.z,.08f}),ImGui::GetColorU32(c.brand_high));
    ImGui::EndChild();ImGui::PopStyleVar();ImGui::PopStyleColor();
    const float footer=30*scale;
    // Fractional row heights can leave a two-pixel scroll range on pages that
    // otherwise fit exactly; reserve that margin instead of showing a
    // full-height scrollbar that scrolls almost nothing.
    const float rounding_margin=4*scale;
    const float body=(std::max)(100.f,ImGui::GetContentRegionAvail().y-footer-rounding_margin-ImGui::GetStyle().ItemSpacing.y);
    const float sidebar=(collapsed_?64.f:222.f)*scale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg,c.background);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{16*scale,20*scale});
    ImGui::BeginChild("##navigation",{sidebar,body},ImGuiChildFlags_AlwaysUseWindowPadding);
    const auto nav_pos=ImGui::GetWindowPos();
    ImGui::GetWindowDrawList()->AddLine({nav_pos.x+sidebar-1,nav_pos.y},
        {nav_pos.x+sidebar-1,nav_pos.y+body},ImGui::GetColorU32(c.border));
    const float inner=ImGui::GetContentRegionAvail().x;
    const float row_height=38*scale;
    const float toggle=24*scale;
    if(!collapsed_){
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(c.muted,"OBSERVATORY");
        ImGui::SameLine();
        ui::align_right(toggle);
    } else {
        ImGui::SetCursorPosX((inner-toggle)*.5f+ImGui::GetStyle().WindowPadding.x);
    }
    const auto toggle_pos=ImGui::GetCursorScreenPos();
    if(ImGui::InvisibleButton("##collapse-navigation",{toggle,row_height*.7f})){collapsed_=!collapsed_;save();}
    const bool toggle_hot=ImGui::IsItemHovered()||(ImGui::IsItemFocused()&&io.NavVisible);
    if(toggle_hot)ImGui::GetWindowDrawList()->AddRectFilled(toggle_pos,
        {toggle_pos.x+toggle,toggle_pos.y+row_height*.7f},ImGui::ColorConvertFloat4ToU32(c.elevated),4*scale);
    {
        const auto mid=ImVec2{toggle_pos.x+toggle*.5f,toggle_pos.y+row_height*.35f};
        const float arm=3.4f*scale;
        auto* draw=ImGui::GetWindowDrawList();
        const auto tint=ImGui::ColorConvertFloat4ToU32(toggle_hot?c.accent:c.secondary);
        if(collapsed_){
            draw->AddLine({mid.x-arm*.6f,mid.y-arm},{mid.x+arm*.4f,mid.y},tint,1.5f*scale);
            draw->AddLine({mid.x+arm*.4f,mid.y},{mid.x-arm*.6f,mid.y+arm},tint,1.5f*scale);
        }else{
            draw->AddLine({mid.x+arm*.6f,mid.y-arm},{mid.x-arm*.4f,mid.y},tint,1.5f*scale);
            draw->AddLine({mid.x-arm*.4f,mid.y},{mid.x+arm*.6f,mid.y+arm},tint,1.5f*scale);
        }
        if(toggle_hot)ImGui::SetTooltip(collapsed_?"Expand navigation":"Collapse navigation");
    }
    ImGui::Spacing();
    for(int i=0;i<7;++i){
        if(i==5){
            ImGui::Dummy({0,12*scale});
            if(!collapsed_)ImGui::TextDisabled("SYSTEM");
            ImGui::Spacing();
        }
        ImGui::PushID(i);
        const auto cursor=ImGui::GetCursorScreenPos();
        const bool selected=page==i;
        ImGui::PushStyleColor(ImGuiCol_Header,{0,0,0,0});
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered,{0,0,0,0});
        ImGui::PushStyleColor(ImGuiCol_HeaderActive,{0,0,0,0});
        if(ImGui::Selectable("##nav",selected,ImGuiSelectableFlags_None,{0,row_height}))navigate(page,i);
        ImGui::PopStyleColor(3);
        const bool hot=ImGui::IsItemHovered()||(ImGui::IsItemFocused()&&io.NavVisible);
        auto* draw=ImGui::GetWindowDrawList();
        if(selected||hot){
            const auto left=selected?c.brand_low:c.elevated;
            const auto right=selected?ImVec4{c.brand_low.x,c.brand_low.y,c.brand_low.z,.45f}:c.elevated;
            draw->AddRectFilledMultiColor(cursor,{cursor.x+inner,cursor.y+row_height},
                ImGui::GetColorU32(left),ImGui::GetColorU32(right),ImGui::GetColorU32(right),ImGui::GetColorU32(left));
            if(selected){
                draw->AddRect(cursor,{cursor.x+inner,cursor.y+row_height},
                    ImGui::GetColorU32(ImVec4{c.accent.x,c.accent.y,c.accent.z,.5f}),4*scale);
                draw->AddLine({cursor.x,cursor.y+8*scale},{cursor.x,cursor.y+row_height-8*scale},
                    ImGui::GetColorU32(c.brand_high),2*scale);
            }
        }
        const float icon_size=17*scale;
        const float icon_x=collapsed_?cursor.x+(inner-icon_size)*.5f:cursor.x+9*scale;
        icon(i,{icon_x,cursor.y+(row_height-icon_size)*.5f},icon_size,
            ImGui::ColorConvertFloat4ToU32(selected?ImVec4{.95f,.98f,1.f,1.f}:hot?c.accent:c.secondary));
        if(!collapsed_)draw->AddText({cursor.x+38*scale,cursor.y+(row_height-ImGui::GetFontSize())*.5f},
            ImGui::ColorConvertFloat4ToU32(selected?ImVec4{.95f,.98f,1.f,1.f}:hot?c.text:c.secondary),titles[i]);
        if(!collapsed_&&i<5) {
            const char shortcut[2]{static_cast<char>('1'+i),'\0'};
            draw->AddText({cursor.x+inner-12*scale,cursor.y+(row_height-ImGui::GetFontSize())*.5f},
                ImGui::GetColorU32(selected?ImVec4{.95f,.98f,1.f,1.f}:c.muted),shortcut);
        }
        if(ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)||(ImGui::IsItemFocused()&&io.NavVisible)) {
            if(i<5)ImGui::SetTooltip("%s  ·  Ctrl+%d",titles[i],i+1);
            else ImGui::SetTooltip("%s",titles[i]);
        }
        ImGui::PopID();
    }
    if(!collapsed_&&ImGui::GetContentRegionAvail().y>150*scale){
        ImGui::Dummy({0,12*scale});
        ImGui::TextDisabled("RESOURCES");
        constexpr std::array resources{"CPU and threads","Memory","Storage and I/O"};
        for(int i=0;i<3;++i){
            ImGui::PushID(100+i);
            const auto cursor=ImGui::GetCursorScreenPos();
            if(ImGui::Selectable("##resource",false,ImGuiSelectableFlags_None,{0,26*scale})){
                if(actions.metric)actions.metric(i);navigate(page,0);
            }
            const bool hot=ImGui::IsItemHovered()||(ImGui::IsItemFocused()&&io.NavVisible);
            auto* draw=ImGui::GetWindowDrawList();
            draw->AddText({cursor.x+10*scale,cursor.y+(26*scale-ImGui::GetFontSize())*.5f},
                ImGui::ColorConvertFloat4ToU32(hot?c.accent:c.muted),resources[i]);
            const auto chevron_x=cursor.x+inner-12*scale;
            const auto chevron_y=cursor.y+13*scale;
            const auto tint=ImGui::ColorConvertFloat4ToU32(hot?c.accent:c.border);
            draw->AddLine({chevron_x-3*scale,chevron_y-3*scale},{chevron_x,chevron_y},tint,1.2f*scale);
            draw->AddLine({chevron_x,chevron_y},{chevron_x-3*scale,chevron_y+3*scale},tint,1.2f*scale);
            if(hot)ImGui::SetTooltip("Open %s on the Overview workspace",resources[i]);
            ImGui::PopID();
        }
    }
    if(!collapsed_&&ImGui::GetContentRegionAvail().y>82*scale){
        const float bottom=ImGui::GetCursorPosY()+ImGui::GetContentRegionAvail().y;
        if(ImGui::GetContentRegionAvail().y>210*scale){
            ui::emblem({nav_pos.x+(sidebar-100*scale)*.5f,nav_pos.y+bottom-190*scale},100*scale,.17f);
        }
        ImGui::SetCursorPosY(bottom-66*scale);
        ImGui::Separator();
        ImGui::Dummy({0,5*scale});
        ImGui::TextColored(c.accent,"LOCAL SYSTEM");
        ImGui::TextDisabled("Windows / x64 / native");
    }
    ImGui::EndChild();ImGui::PopStyleVar();ImGui::PopStyleColor();
    ImGui::SameLine(0,0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{20*scale,18*scale});
    ImGui::BeginChild("##main-workspace",{0,body},ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    const auto main_pos=ImGui::GetWindowPos();
    ui::canvas_skin(main_pos,{main_pos.x+ImGui::GetWindowWidth(),main_pos.y+ImGui::GetWindowHeight()});
    // The matching end() renders the status strip after the workspace content.
    status_=status;
    palette(page,actions);
}
void Workspace::end() {
    ImGui::EndChild();
    ImGui::PushStyleColor(ImGuiCol_ChildBg,ui::colors().background);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{12*ui::scale(),2*ui::scale()});
    ImGui::BeginChild("##status",{0,0},ImGuiChildFlags_AlwaysUseWindowPadding,ImGuiWindowFlags_NoScrollbar);
    ui::badge(status_.label.c_str(),status_.tone,status_.tone==ui::Tone::success||status_.tone==ui::Tone::info);
    ImGui::SameLine();ImGui::TextDisabled("%s",status_.view_only ? "Report Viewer · view only" : status_.offline?"Historical recording":"Windows counters · 1 s");
    if(status_.age){ImGui::SameLine();ImGui::TextDisabled("View refreshed %.1f s ago",*status_.age);}
    if(ImGui::GetWindowWidth()>900*ui::scale()){
        ImGui::SameLine();ImGui::TextDisabled("ETW refresh %u ms",status_.refresh_ms);
        ImGui::SameLine();if(status_.loss_known)ImGui::TextDisabled("Lost %llu events / %llu buffers",static_cast<unsigned long long>(status_.dropped),static_cast<unsigned long long>(status_.buffers_lost));
        else ImGui::TextDisabled("Loss totals unavailable");
    }
    if(status_.recording){ImGui::SameLine();ui::badge("Recording",ui::Tone::warning);}
    // Signature at the end of the status strip: identity without extra chrome.
    constexpr const char* signature="TITAN MONITOR / NATIVE TELEMETRY";
    const float mark_size=13*ui::scale();
    const float signature_width=mark_size+6*ui::scale()+ImGui::CalcTextSize(signature).x;
    if(ImGui::GetWindowWidth()>980*ui::scale()){
        ImGui::SameLine();
        ui::align_right(signature_width);
        ui::live_dot(ui::colors().accent,false);
        ImGui::SameLine(0,6*ui::scale());
        ImGui::TextDisabled("%s",signature);
    }
    ImGui::EndChild();ImGui::PopStyleVar();ImGui::PopStyleColor();ImGui::End();
}
void Workspace::palette(int& page,const WorkspaceActions& actions){
    if(palette_requested_){ImGui::OpenPopup("Command palette");palette_requested_=false;command_.fill(0);}
    const auto* viewport=ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({viewport->WorkPos.x+viewport->WorkSize.x*.5f,viewport->WorkPos.y+90*ui::scale()},ImGuiCond_Appearing,{.5f,0});
    ImGui::SetNextWindowSize({520*ui::scale(),0},ImGuiCond_Appearing);
    if(!ImGui::BeginPopup("Command palette",ImGuiWindowFlags_NoMove|ImGuiWindowFlags_AlwaysAutoResize))return;
    ui::brand_mark(26*ui::scale(),1.f);
    ImGui::SameLine(0,10*ui::scale());
    ImGui::BeginGroup();
    ImGui::SetWindowFontScale(1.18f);
    ImGui::TextUnformatted("Command palette");
    ImGui::SetWindowFontScale(1.f);
    ImGui::TextDisabled("Navigate, investigate, or open a recording.");
    ImGui::EndGroup();
    ImGui::Spacing();
    if(ImGui::IsWindowAppearing())ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);ImGui::InputTextWithHint("##command","Type a destination or action",command_.data(),command_.size());
    for(int i=0;i<7;++i)if(contains(titles[i],command_.data())&&ImGui::Selectable(titles[i])){navigate(page,i);ImGui::CloseCurrentPopup();}
    if(contains("Open recording",command_.data())&&ImGui::Selectable("Open recording  ·  Ctrl+O")){if(actions.open_trace)actions.open_trace();ImGui::CloseCurrentPopup();}
    if(actions.connect&&contains("Start capture",command_.data())&&ImGui::Selectable("Start capture...")){actions.connect();ImGui::CloseCurrentPopup();}
    if(actions.report_viewer&&contains("Report Viewer",command_.data())&&ImGui::Selectable("Report Viewer...")){actions.report_viewer();ImGui::CloseCurrentPopup();}
    if(command_[0]&&ImGui::Selectable("Search processes for this text")){if(actions.search)actions.search(command_.data());navigate(page,1);ImGui::CloseCurrentPopup();}
    if(ImGui::IsKeyPressed(ImGuiKey_Escape))ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
void Workspace::settings(HWND owner, bool view_only){
    ui::page_heading("Workspace settings","Appearance, density and workspace controls. Saved for your Windows account.");
    ImGui::SeparatorText("Appearance");
    if(ImGui::Checkbox("Dark appearance",&dark_)){changed_=true;save();}
    int density=static_cast<int>(density_);
    constexpr std::array modes{"Comfortable","Compact","Expert"};
    ImGui::SetNextItemWidth(240*ui::scale());
    if(ImGui::Combo("Information density",&density,modes.data(),3)){density_=static_cast<ui::Density>(density);ui::set_density(density_);changed_=true;save();}
    ImGui::TextDisabled("Density changes spacing and type scale; collection is unchanged.");
    if(ImGui::Checkbox("Collapsed navigation",&collapsed_))save();
    ImGui::SetNextItemWidth(240*ui::scale());
    ImGui::SliderFloat("Inspector width",&inspector_width_,260,640,"%.0f logical px");
    if(ImGui::IsItemDeactivatedAfterEdit())save();
    ImGui::SeparatorText("Capture recordings");
    ImGui::BeginDisabled(view_only);
    ImGui::TextWrapped("Save folder: %s", utf8(recordings_folder_).c_str());
    if (ImGui::Button("Choose recordings folder...")) {
        if (const auto folder = choose_folder(owner, recordings_folder_)) { recordings_folder_ = *folder; save(); }
    }
    ImGui::SameLine();
    if (ImGui::Button("Use Documents default")) { recordings_folder_ = default_recordings_folder(); save(); }
    ImGui::EndDisabled();
    ImGui::TextWrapped("Start capture lets you select event categories. Stop capture saves a .titan recording here. System-wide recording requests administrator access.");
    ImGui::SeparatorText("Keyboard");
    ImGui::TextUnformatted("Ctrl+K   Command palette\nCtrl+F   Search processes\nCtrl+O   Open recording\nCtrl+1–5   Switch workspace\nTab / Shift+Tab   Move focus\nEnter / Space   Activate control");
    ImGui::SeparatorText("Layout");
    if(ImGui::Button("Reset presentation preferences")){dark_=true;collapsed_=false;density_=ui::Density::compact;inspector_width_=340;ui::set_density(density_);changed_=true;save();}
    ImGui::TextWrapped("Table columns can be resized, reordered and configured from their headers. Window and table layouts are saved separately by ImGui.");
    ImGui::SeparatorText("Display");
    ImGui::Text("Window DPI  %u",GetDpiForWindow(owner));
    ImGui::TextDisabled("Native window controls, keyboard navigation and per-monitor scaling.");
}
}
