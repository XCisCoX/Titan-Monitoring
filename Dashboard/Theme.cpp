#include "Dashboard/Theme.hpp"

#include <implot.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace titan::dashboard::ui {
namespace {

constexpr ImVec4 rgb(std::uint32_t value) {
    return {static_cast<float>((value >> 16) & 255) / 255.f,
            static_cast<float>((value >> 8) & 255) / 255.f,
            static_cast<float>(value & 255) / 255.f, 1.f};
}

constexpr ImVec4 opacity(ImVec4 color, float alpha) {
    color.w = alpha;
    return color;
}

constexpr ImVec4 mix(const ImVec4& first, const ImVec4& second, float amount) {
    return {first.x + (second.x - first.x) * amount,
            first.y + (second.y - first.y) * amount,
            first.z + (second.z - first.z) * amount,
            first.w + (second.w - first.w) * amount};
}

constexpr Palette obsidian{
    rgb(0x030A15), rgb(0x071323), rgb(0x102945), rgb(0x1B3B60),
    rgb(0x29BDFF), rgb(0xEFF7FF), rgb(0xABC1DA), rgb(0x8FA8C5),
    rgb(0x5BE785), rgb(0xFFB83E), rgb(0xFF738D), rgb(0x6ACDFF),
    {rgb(0x24B7FF), rgb(0xB17AFF), rgb(0x74E84D), rgb(0xFFB33B),
     rgb(0xFF738D), rgb(0x43DCD3), rgb(0xEF9EE5), rgb(0xAECDED)},
    rgb(0x48CDFF), rgb(0x075BD6)
};

constexpr Palette daylight{
    rgb(0xEAF1FC), rgb(0xF8FBFF), rgb(0xE0EBFA), rgb(0xB7CDE8),
    rgb(0x075AC5), rgb(0x132A48), rgb(0x435F82), rgb(0x526D90),
    rgb(0x15733F), rgb(0x8C5600), rgb(0xB72C49), rgb(0x075AC5),
    {rgb(0x086ACE), rgb(0x7A3CD0), rgb(0x367E19), rgb(0xA36400),
     rgb(0xB72C49), rgb(0x0B7C85), rgb(0xA34099), rgb(0x546E8C)},
    rgb(0x128BF1), rgb(0x063C96)
};

const Palette* active = &obsidian;
Density active_density = Density::compact;
float dpi_scale = 1.f;
ImFont* normal_font{};
ImFont* mono_font{};
ImFont* display_font{};
ImTextureID brand_image{};
ImVec2 brand_size{};

ImU32 alpha(ImVec4 color, float value) {
    color.w = value;
    return ImGui::GetColorU32(color);
}

ImVec4 tone_color(Tone tone) {
    switch (tone) {
    case Tone::info: return active->info;
    case Tone::success: return active->success;
    case Tone::warning: return active->warning;
    case Tone::critical: return active->critical;
    default: return active->secondary;
    }
}

void style_plots(bool dark) {
    if (!ImPlot::GetCurrentContext()) return;
    auto& plot = ImPlot::GetStyle();
    plot = ImPlotStyle{};
    const auto& palette = *active;
    auto* color = plot.Colors;
    color[ImPlotCol_FrameBg] = {0, 0, 0, 0};
    color[ImPlotCol_PlotBg] = opacity(palette.background, .5f);
    color[ImPlotCol_PlotBorder] = palette.border;
    color[ImPlotCol_LegendBg] = palette.surface;
    color[ImPlotCol_LegendBorder] = palette.border;
    color[ImPlotCol_LegendText] = palette.secondary;
    color[ImPlotCol_TitleText] = palette.text;
    color[ImPlotCol_InlayText] = palette.text;
    color[ImPlotCol_AxisText] = palette.secondary;
    color[ImPlotCol_AxisGrid] = opacity(palette.border, .58f);
    color[ImPlotCol_AxisTick] = palette.border;
    color[ImPlotCol_AxisBg] = {0, 0, 0, 0};
    color[ImPlotCol_AxisBgHovered] = opacity(palette.accent, .08f);
    color[ImPlotCol_AxisBgActive] = opacity(palette.accent, .16f);
    color[ImPlotCol_Selection] = opacity(palette.accent, .3f);
    color[ImPlotCol_Crosshairs] = palette.secondary;
    color[ImPlotCol_ErrorBar] = palette.text;
    // Item colors remain automatic so each labeled series gets its own color.
    const auto* colormap_name = dark ? "TITAN Obsidian" : "TITAN Daylight";
    auto colormap = ImPlot::GetColormapIndex(colormap_name);
    if (colormap < 0)
        colormap = ImPlot::AddColormap(colormap_name, palette.series.data(),
                                      static_cast<int>(palette.series.size()), true);
    plot.Colormap = colormap;
    plot.LineWeight = 2.f * dpi_scale;
    plot.MarkerSize = 3.f * dpi_scale;
    plot.MarkerWeight = dpi_scale;
    plot.ErrorBarSize = 4.f * dpi_scale;
    plot.ErrorBarWeight = dpi_scale;
    plot.PlotBorderSize = 0;
    plot.MajorTickLen = {4.f * dpi_scale, 4.f * dpi_scale};
    plot.MinorTickLen = {2.f * dpi_scale, 2.f * dpi_scale};
    plot.MajorTickSize = plot.MinorTickSize = {dpi_scale, dpi_scale};
    plot.MajorGridSize = plot.MinorGridSize = {dpi_scale, dpi_scale};
    const float padding = active_density == Density::comfortable ? 12.f : 8.f;
    plot.PlotPadding = {padding * dpi_scale, padding * dpi_scale};
    plot.LabelPadding = {6.f * dpi_scale, 6.f * dpi_scale};
    plot.LegendPadding = {8.f * dpi_scale, 8.f * dpi_scale};
    plot.LegendInnerPadding = {6.f * dpi_scale, 4.f * dpi_scale};
    plot.LegendSpacing = {8.f * dpi_scale, 4.f * dpi_scale};
    plot.MousePosPadding = {8.f * dpi_scale, 8.f * dpi_scale};
    plot.AnnotationPadding = {4.f * dpi_scale, 4.f * dpi_scale};
    plot.PlotDefaultSize = {400.f * dpi_scale, 240.f * dpi_scale};
    plot.PlotMinSize = {120.f * dpi_scale, 75.f * dpi_scale};
    plot.UseISO8601 = true;
    plot.Use24HourClock = true;
    ImPlot::BustColorCache();
}

}

const Palette& colors() { return *active; }
Density density() { return active_density; }
float scale() { return dpi_scale; }

void apply_theme(float dpi, bool dark, Density presentation_density) {
    dpi_scale = std::isfinite(dpi) && dpi > 0.f ? std::clamp(dpi, .75f, 4.f) : 1.f;
    active = dark ? &obsidian : &daylight;
    switch (presentation_density) {
    case Density::comfortable:
    case Density::compact:
    case Density::expert: active_density = presentation_density; break;
    default: active_density = Density::compact; break;
    }
    if (!ImGui::GetCurrentContext()) return;

    // Start from logical pixels on every application; never multiply a style
    // that has already been scaled by a previous theme or DPI change.
    auto& style = ImGui::GetStyle();
    style = ImGuiStyle{};
    if (dark) ImGui::StyleColorsDark(&style);
    else ImGui::StyleColorsLight(&style);
    const auto& palette = *active;
    const auto hovered = mix(palette.elevated, palette.accent, dark ? .13f : .09f);
    const auto pressed = mix(palette.elevated, palette.accent, dark ? .23f : .17f);
    const auto selected = mix(palette.elevated, palette.brand_low, dark ? .55f : .18f);
    auto* color = style.Colors;
    color[ImGuiCol_Text] = palette.text;
    color[ImGuiCol_TextDisabled] = palette.muted;
    color[ImGuiCol_WindowBg] = palette.surface;
    color[ImGuiCol_ChildBg] = palette.surface;
    color[ImGuiCol_PopupBg] = palette.elevated;
    color[ImGuiCol_Border] = palette.border;
    color[ImGuiCol_BorderShadow] = {0, 0, 0, 0};
    color[ImGuiCol_FrameBg] = dark ? palette.background : palette.elevated;
    color[ImGuiCol_FrameBgHovered] = hovered;
    color[ImGuiCol_FrameBgActive] = pressed;
    color[ImGuiCol_TitleBg] = palette.background;
    color[ImGuiCol_TitleBgActive] = palette.elevated;
    color[ImGuiCol_TitleBgCollapsed] = palette.background;
    color[ImGuiCol_MenuBarBg] = palette.background;
    color[ImGuiCol_ScrollbarBg] = opacity(palette.background, .5f);
    color[ImGuiCol_ScrollbarGrab] = mix(palette.border, palette.secondary, .2f);
    color[ImGuiCol_ScrollbarGrabHovered] = mix(palette.border, palette.secondary, .45f);
    color[ImGuiCol_ScrollbarGrabActive] = palette.secondary;
    color[ImGuiCol_CheckMark] = palette.accent;
    color[ImGuiCol_SliderGrab] = opacity(palette.accent, .8f);
    color[ImGuiCol_SliderGrabActive] = palette.accent;
    color[ImGuiCol_Button] = palette.elevated;
    color[ImGuiCol_ButtonHovered] = hovered;
    color[ImGuiCol_ButtonActive] = pressed;
    color[ImGuiCol_Header] = selected;
    color[ImGuiCol_HeaderHovered] = hovered;
    color[ImGuiCol_HeaderActive] = pressed;
    color[ImGuiCol_Separator] = palette.border;
    color[ImGuiCol_SeparatorHovered] = opacity(palette.accent, .7f);
    color[ImGuiCol_SeparatorActive] = palette.accent;
    color[ImGuiCol_ResizeGrip] = opacity(palette.secondary, .22f);
    color[ImGuiCol_ResizeGripHovered] = opacity(palette.accent, .7f);
    color[ImGuiCol_ResizeGripActive] = palette.accent;
    color[ImGuiCol_TabHovered] = hovered;
    color[ImGuiCol_Tab] = palette.background;
    color[ImGuiCol_TabSelected] = selected;
    color[ImGuiCol_TabSelectedOverline] = palette.accent;
    color[ImGuiCol_TabDimmed] = palette.background;
    color[ImGuiCol_TabDimmedSelected] = palette.elevated;
    color[ImGuiCol_TabDimmedSelectedOverline] = palette.secondary;
    color[ImGuiCol_DockingPreview] = opacity(palette.accent, .32f);
    color[ImGuiCol_DockingEmptyBg] = palette.background;
    color[ImGuiCol_PlotLines] = palette.accent;
    color[ImGuiCol_PlotLinesHovered] = palette.info;
    color[ImGuiCol_PlotHistogram] = palette.accent;
    color[ImGuiCol_PlotHistogramHovered] = palette.info;
    color[ImGuiCol_TableHeaderBg] = mix(palette.surface, palette.elevated, .6f);
    color[ImGuiCol_TableBorderStrong] = palette.border;
    color[ImGuiCol_TableBorderLight] = mix(palette.surface, palette.border, .55f);
    color[ImGuiCol_TableRowBg] = {0, 0, 0, 0};
    color[ImGuiCol_TableRowBgAlt] = opacity(palette.elevated, .22f);
    color[ImGuiCol_TextLink] = palette.accent;
    color[ImGuiCol_TextSelectedBg] = opacity(palette.accent, dark ? .28f : .2f);
    color[ImGuiCol_DragDropTarget] = palette.accent;
    color[ImGuiCol_NavCursor] = palette.accent;
    color[ImGuiCol_NavWindowingHighlight] = palette.accent;
    color[ImGuiCol_NavWindowingDimBg] = opacity(palette.background, .55f);
    color[ImGuiCol_ModalWindowDimBg] = opacity(palette.background, .7f);

    const bool comfortable = active_density == Density::comfortable;
    const bool expert = active_density == Density::expert;
    style.WindowPadding = comfortable ? ImVec2(16, 16) : expert ? ImVec2(8, 8) : ImVec2(12, 12);
    style.FramePadding = comfortable ? ImVec2(10, 6) : expert ? ImVec2(6, 3) : ImVec2(8, 4);
    style.CellPadding = comfortable ? ImVec2(10, 5) : expert ? ImVec2(6, 2) : ImVec2(8, 3);
    style.ItemSpacing = comfortable ? ImVec2(8, 8) : expert ? ImVec2(6, 4) : ImVec2(8, 6);
    style.ItemInnerSpacing = {4, 4};
    style.WindowMinSize = {240, 160};
    style.WindowRounding = 0;
    style.ChildRounding = 6;
    style.FrameRounding = style.TabRounding = 5;
    style.PopupRounding = 10;
    style.ScrollbarRounding = style.GrabRounding = 4;
    style.WindowBorderSize = style.ChildBorderSize = style.PopupBorderSize = 1;
    style.FrameBorderSize = 1;
    style.TabBorderSize = 0;
    style.TabBarBorderSize = 1;
    style.TabBarOverlineSize = 2;
    style.ScrollbarSize = comfortable ? 14.f : expert ? 10.f : 12.f;
    style.GrabMinSize = 10;
    style.IndentSpacing = comfortable ? 20.f : 16.f;
    style.SeparatorTextBorderSize = 1;
    style.SeparatorTextPadding = {0, comfortable ? 8.f : 6.f};
    style.DisabledAlpha = .65f;
    style.ScaleAllSizes(dpi_scale);

    auto& io = ImGui::GetIO();
    io.FontGlobalScale = comfortable ? 1.f : expert ? 14.f / 16.f : 15.f / 16.f;
    style_plots(dark);
}

void set_density(Density presentation_density) {
    apply_theme(dpi_scale, active == &obsidian, presentation_density);
}

void set_fonts(ImFont* normal, ImFont* mono, ImFont* display) {
    normal_font = normal;
    mono_font = mono;
    display_font = display ? display : normal;
    if (ImGui::GetCurrentContext() && normal_font) ImGui::GetIO().FontDefault = normal_font;
}

void display_text(const char* label, float logical_size) {
    auto* font = display_font ? display_font : ImGui::GetFont();
    const float size = logical_size * dpi_scale;
    const auto position = ImGui::GetCursorScreenPos();
    const auto extent = font->CalcTextSizeA(size, FLT_MAX, 0.f, label);
    ImGui::GetWindowDrawList()->AddText(font, size, position, ImGui::GetColorU32(active->text), label);
    ImGui::Dummy({extent.x, extent.y});
}

void set_brand_texture(ImTextureID texture, ImVec2 pixels) {
    brand_image = texture;
    brand_size = pixels;
}

ImTextureID brand_texture() { return brand_image; }
ImVec2 brand_texture_size() { return brand_size; }
ImVec4 brand_high() { return active->brand_high; }
ImVec4 brand_low() { return active->brand_low; }

float pulse() {
    return .5f + .5f * std::sin(static_cast<float>(ImGui::GetTime()) * 2.2f);
}

void brand_mark(float height, float alpha_value) {
    const auto start = ImGui::GetCursorScreenPos();
    emblem(start, height, alpha_value);
    ImGui::Dummy({height, height});
}

void emblem(ImVec2 start, float size, float alpha_value) {
    auto* draw = ImGui::GetWindowDrawList();
    const auto p = [&](float x, float y) { return ImVec2{start.x + x * size, start.y + y * size}; };
    const ImVec2 crown[]{p(.03f,.08f),p(.97f,.08f),p(.76f,.38f),p(.84f,.18f),p(.16f,.18f),p(.24f,.38f)};
    for (int i = 0; i < 6; ++i)
        draw->AddLine(crown[i], crown[(i+1)%6], alpha(active->brand_high, .09f * alpha_value), 5.f * dpi_scale);
    draw->AddTriangleFilled(crown[0], crown[1], p(.5f,.14f), alpha(active->brand_high, alpha_value));
    draw->AddTriangleFilled(crown[0], p(.5f,.14f), crown[4], alpha(active->info, alpha_value));
    draw->AddTriangleFilled(crown[1], crown[3], p(.5f,.14f), alpha(active->accent, alpha_value));
    draw->AddTriangleFilled(crown[0], crown[4], crown[5], alpha(active->brand_low, alpha_value));
    draw->AddTriangleFilled(crown[1], crown[2], crown[3], alpha(active->brand_low, alpha_value));
    draw->AddPolyline(crown, 6, alpha(active->brand_high, alpha_value), ImDrawFlags_Closed, dpi_scale);
    const ImVec2 left=p(.34f,.3f), right=p(.66f,.3f), center=p(.5f,.4f), tip=p(.5f,.94f);
    draw->AddTriangleFilled(left, right, center, alpha(active->brand_high, alpha_value));
    draw->AddTriangleFilled(left, center, tip, alpha(active->accent, alpha_value));
    draw->AddTriangleFilled(center, right, tip, alpha(active->brand_low, alpha_value));
    draw->AddLine(left, tip, alpha(active->brand_high, .8f * alpha_value), dpi_scale);
    draw->AddLine(center, tip, alpha(active->brand_high, alpha_value), dpi_scale);
}

void canvas_skin(ImVec2 start, ImVec2 end) {
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilledMultiColor(start, end,
        ImGui::GetColorU32(mix(active->surface, active->brand_low, .08f)),
        ImGui::GetColorU32(active->background), ImGui::GetColorU32(active->background),
        ImGui::GetColorU32(active->surface));
    const float step = 48.f * dpi_scale;
    for (float x = start.x; x < end.x; x += step)
        draw->AddLine({x,start.y},{x,end.y}, alpha(active->accent, .025f));
    for (float y = start.y; y < end.y; y += step)
        draw->AddLine({start.x,y},{end.x,y}, alpha(active->accent, .025f));
}

void panel_skin(ImVec2 start, ImVec2 end, ImVec4 tint, bool selected) {
    auto* draw = ImGui::GetWindowDrawList();
    const auto top = mix(active->surface, tint, selected ? .14f : .065f);
    draw->AddRectFilledMultiColor({start.x+1,start.y+1},{end.x-1,end.y-1},
        ImGui::GetColorU32(top),ImGui::GetColorU32(top),
        ImGui::GetColorU32(active->surface),ImGui::GetColorU32(active->surface));
    if (selected) {
        draw->AddRect({start.x+1,start.y+1},{end.x-1,end.y-1},alpha(tint,.09f),5.f*dpi_scale,0,6.f*dpi_scale);
    }
    draw->AddRect(start,end,alpha(selected?tint:active->border,selected?.8f:1.f),5.f*dpi_scale);
    const float length = (std::min)((end.x-start.x)*.35f, 90.f*dpi_scale);
    draw->AddLine({start.x+8*dpi_scale,start.y},{start.x+length,start.y},alpha(tint,.8f),1.5f*dpi_scale);
    draw->AddLine({end.x-20*dpi_scale,end.y},{end.x-7*dpi_scale,end.y},alpha(tint,.6f),dpi_scale);
}

void brand_glow(const ImVec2& center, float radius, float strength) {
    auto* draw = ImGui::GetWindowDrawList();
    constexpr int bands = 7;
    for (int band = bands; band >= 1; --band) {
        const float share = static_cast<float>(band) / bands;
        draw->AddCircleFilled(center, radius * share,
            alpha(active->brand_high, strength * (1.f - share) * .55f), 48);
    }
}

bool action_chip(const char* label, bool primary) {
    if (!label || !*label) return false;
    const auto text = ImGui::CalcTextSize(label);
    const float height = ImGui::GetFrameHeight();
    const float pad = 12.f * dpi_scale;
    const ImVec2 size{text.x + 2.f * pad, height};
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    const bool pressed = ImGui::InvisibleButton("##chip", size);
    const bool hot = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    ImGui::PopID();

    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end{start.x + size.x, start.y + size.y};
    const float rounding = 4.f * dpi_scale;
    if (primary) {
        const auto fill = mix(active->brand_low, active->accent, held ? .16f : hot ? .26f : .2f);
        draw->AddRect(start,end,alpha(active->accent,hot?.3f:.12f),rounding,0,5.f*dpi_scale);
        draw->AddRectFilledMultiColor(start,end,ImGui::GetColorU32(fill),ImGui::GetColorU32(fill),
            ImGui::GetColorU32(active->brand_low),ImGui::GetColorU32(active->brand_low));
        draw->AddRect(start,end,alpha(active->brand_high,.8f),rounding);
    } else {
        draw->AddRectFilled(start, end, ImGui::GetColorU32(hot ? active->elevated : mix(active->surface, active->elevated, .5f)),
            rounding);
        draw->AddRect(start, end, alpha(active->secondary, hot ? .55f : .28f), rounding);
    }
    draw->AddText({start.x + pad, start.y + (height - text.y) * .5f},
        ImGui::GetColorU32(primary ? rgb(0xF4FAFF) : (hot ? active->text : active->secondary)), label);
    return pressed;
}

void live_dot(ImVec4 color, bool animated) {
    const float size = 7.f * dpi_scale;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImGui::Dummy({size, ImGui::GetTextLineHeight()});
    const ImVec2 center{start.x + size * .5f, start.y + ImGui::GetTextLineHeight() * .5f};
    auto* draw = ImGui::GetWindowDrawList();
    if (animated) {
        const float breath = pulse();
        draw->AddCircle(center, size * (.75f + .55f * breath), alpha(color, .35f * (1.f - breath)), 24, 1.2f * dpi_scale);
    }
    draw->AddCircleFilled(center, size * .42f, ImGui::GetColorU32(color), 16);
}

ImFont* monospace() {
    if (mono_font) return mono_font;
    if (normal_font) return normal_font;
    return ImGui::GetCurrentContext() ? ImGui::GetFont() : nullptr;
}

static bool draw_heading(const char* title, const char* description, const char* action,
                         const char* action_tooltip, float title_size) {
    const float start_x = ImGui::GetCursorPosX();
    display_text(title ? title : "", title_size);
    const float title_end = ImGui::GetItemRectMax().x;
    const float title_top = ImGui::GetItemRectMin().y;

    bool pressed{};
    bool placed = true;
    if (action && *action) {
        const float gap = 16.f * dpi_scale;
        const float button_width = ImGui::CalcTextSize(action).x + 24.f * dpi_scale;
        const float content_right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        placed = content_right - title_end > button_width + gap;
        if (placed) {
            ImGui::SetCursorScreenPos({content_right - button_width, title_top});
            pressed = action_chip(action, true);
            if (action_tooltip && *action_tooltip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", action_tooltip);
            ImGui::SetCursorPosX(start_x);
        }
    }
    if (description && *description) {
        ImGui::PushStyleColor(ImGuiCol_Text, active->secondary);
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextUnformatted(description);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
    if (action && *action && !placed) {
        pressed = action_chip(action, true);
        if (action_tooltip && *action_tooltip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", action_tooltip);
    }
    ImGui::Dummy({0, 4.f * dpi_scale});
    return pressed;
}

bool section_heading(const char* title, const char* description, const char* action, const char* tooltip) {
    return draw_heading(title, description, action, tooltip, 18.f);
}

bool page_heading(const char* title, const char* description, const char* action, const char* tooltip) {
    const bool pressed = draw_heading(title, description, action, tooltip, 30.f);
    ImGui::Dummy({0, 8.f * dpi_scale});
    return pressed;
}

void badge(const char* label, Tone tone, bool live) {
    if (!label || !*label) return;
    const auto foreground = tone_color(tone);
    const auto text_size = ImGui::CalcTextSize(label);
    const ImVec2 padding{8.f * dpi_scale, 3.f * dpi_scale};
    const ImVec2 size{text_size.x + 2.f * padding.x + 8.f * dpi_scale,
                      text_size.y + 2.f * padding.y};
    const auto start = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end{start.x + size.x, start.y + size.y};
    draw->AddRectFilled(start, end, ImGui::GetColorU32(mix(active->surface, foreground, .1f)), 4.f * dpi_scale);
    draw->AddRect(start, end, ImGui::GetColorU32(opacity(foreground, .25f)), 4.f * dpi_scale);
    const ImVec2 dot{start.x + padding.x, start.y + size.y * .5f};
    if (live) {
        const float breath = pulse();
        draw->AddCircle(dot, 2.f * dpi_scale + 4.f * dpi_scale * breath,
                        ImGui::GetColorU32(opacity(foreground, .45f * (1.f - breath))), 20, 1.2f * dpi_scale);
    }
    draw->AddCircleFilled(dot, 2.f * dpi_scale, ImGui::GetColorU32(foreground));
    draw->AddText({start.x + padding.x + 8.f * dpi_scale, start.y + padding.y},
                  ImGui::GetColorU32(foreground), label);
}

void empty_state(const char* title, const char* detail, bool spacious) {
    if (spacious && ImGui::GetContentRegionAvail().x > 420.f * dpi_scale) {
        const char* heading = title && *title ? title : "Unavailable";
        const char* description = detail ? detail : "";
        const auto start = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const float height = 240.f * dpi_scale;
        const ImVec2 end{start.x + width, start.y + height};
        auto* draw = ImGui::GetWindowDrawList();
        panel_skin(start,end,active->accent);
        const ImVec2 center{start.x + width * .5f, start.y + 57.f * dpi_scale};
        brand_glow(center,48.f*dpi_scale,.15f);
        emblem({center.x-28.f*dpi_scale,center.y-28.f*dpi_scale},56.f*dpi_scale);
        auto* font = display_font ? display_font : ImGui::GetFont();
        const float size = 23.f * dpi_scale;
        const auto extent = font->CalcTextSizeA(size, FLT_MAX, 0.f, heading);
        draw->AddText(font, size, {start.x + (width - extent.x) * .5f, start.y + 106.f * dpi_scale},
            ImGui::GetColorU32(active->text), heading);
        const float wrap = (std::min)(540.f * dpi_scale, width - 48.f * dpi_scale);
        const auto body = ImGui::CalcTextSize(description, nullptr, false, wrap);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
            {start.x + (width - body.x) * .5f, start.y + 149.f * dpi_scale},
            ImGui::GetColorU32(active->secondary), description, nullptr, wrap);
        ImGui::Dummy({width, height});
        return;
    }
    const float pad = 12.f * dpi_scale;
    const float icon = 15.f * dpi_scale;
    const float gap = 10.f * dpi_scale;
    const float spacing = 4.f * dpi_scale;
    const float avail = (std::max)(120.f, ImGui::GetContentRegionAvail().x);
    const float text_width = (std::max)(60.f, avail - 2.f * pad - icon - gap);
    const char* heading = title && *title ? title : "Unavailable";
    const bool has_detail = detail && *detail;
    const auto title_size = ImGui::CalcTextSize(heading);
    const auto detail_size = has_detail ? ImGui::CalcTextSize(detail, nullptr, false, text_width) : ImVec2{0, 0};
    const float height = 2.f * pad + title_size.y + (has_detail ? spacing + detail_size.y : 0.f);

    const ImVec2 start = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end{start.x + avail, start.y + height};
    draw->AddRectFilled(start, end, ImGui::GetColorU32(mix(active->surface, active->elevated, .45f)), 4.f * dpi_scale);
    draw->AddRect(start, end, ImGui::GetColorU32(active->border), 4.f * dpi_scale);

    // Small neutral information mark; a color-independent cue, not a severity.
    const ImVec2 mark{start.x + pad + icon * .5f, start.y + pad + title_size.y * .5f};
    draw->AddCircle(mark, icon * .5f, ImGui::GetColorU32(active->secondary), 0, 1.2f * dpi_scale);
    draw->AddLine({mark.x, mark.y - icon * .22f}, {mark.x, mark.y + icon * .06f},
                  ImGui::GetColorU32(active->secondary), 1.4f * dpi_scale);
    draw->AddCircleFilled({mark.x, mark.y + icon * .22f}, 1.1f * dpi_scale, ImGui::GetColorU32(active->secondary));

    const float text_x = start.x + pad + icon + gap;
    draw->AddText({text_x, start.y + pad}, ImGui::GetColorU32(active->text), heading);
    if (has_detail) {
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), {text_x, start.y + pad + title_size.y + spacing},
                      ImGui::GetColorU32(active->secondary), detail, nullptr, text_width);
    }
    if (brand_image && avail > 240.f * dpi_scale) {
        const float mark = (std::min)(height - 2.f * pad, 44.f * dpi_scale);
        const float mark_width = mark * brand_size.x / (std::max)(1.f, brand_size.y);
        const ImVec2 mark_max{end.x - pad, end.y - pad};
        draw->AddImage(brand_image, {mark_max.x - mark_width, mark_max.y - mark}, mark_max,
                       {0, 0}, {1, 1}, alpha(active->text, .05f));
    }
    ImGui::Dummy({avail, height});
}

void keycap(const char* label) {
    if (!label || !*label) return;
    const auto text = ImGui::CalcTextSize(label);
    const float height = ImGui::GetFrameHeight();
    const float pad = 6.f * dpi_scale;
    const ImVec2 size{text.x + 2.f * pad, height};
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end{start.x + size.x, start.y + size.y};
    draw->AddRectFilled(start, end, ImGui::GetColorU32(mix(active->background, active->border, .35f)), 4.f * dpi_scale);
    draw->AddRect(start, end, ImGui::GetColorU32(active->border), 4.f * dpi_scale);
    draw->AddText({start.x + pad, start.y + (height - text.y) * .5f}, ImGui::GetColorU32(active->muted), label);
}

void align_right(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const float target = right - width;
    if (target > ImGui::GetCursorScreenPos().x) ImGui::SetCursorScreenPos({target, ImGui::GetCursorScreenPos().y});
}

}
