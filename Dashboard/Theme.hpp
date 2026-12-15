#pragma once

#include <imgui.h>

#include <array>

namespace titan::dashboard::ui {

enum class Density { comfortable, compact, expert };
enum class Tone { neutral, info, success, warning, critical };

struct Palette {
    ImVec4 background, surface, elevated, border;
    ImVec4 accent, text, secondary, muted;
    ImVec4 success, warning, critical, info;
    std::array<ImVec4, 8> series;
    // Brand gradient sampled from the TITAN mark; used for identity surfaces.
    ImVec4 brand_high{0.25f, 0.82f, 1.f, 1.f};
    ImVec4 brand_low{0.03f, 0.22f, 0.72f, 1.f};
};

const Palette& colors();
void apply_theme(float dpi, bool dark, Density density);
Density density();
void set_density(Density density);
float scale();

// Brand mark. Native initialization decodes the packaged logo into a GPU
// texture and registers it here; every drawing helper falls back to the line
// icon family when the texture is unavailable.
void set_brand_texture(ImTextureID texture, ImVec2 pixels);
ImTextureID brand_texture();
ImVec2 brand_texture_size();
void brand_mark(float height, float alpha = 1.f);
void emblem(ImVec2 position, float size, float alpha = 1.f);
void panel_skin(ImVec2 start, ImVec2 end, ImVec4 accent, bool selected = false);
void canvas_skin(ImVec2 start, ImVec2 end);
void brand_glow(const ImVec2& center, float radius, float strength);
ImVec4 brand_high();
ImVec4 brand_low();
// Slow breathing value in [0,1] for live indicators; presentation only.
float pulse();

// Rounded action chip with an optional brand-filled treatment. Returns true
// when pressed. Sized from the current font so it follows density and DPI.
bool action_chip(const char* label, bool primary = false);
// Small status dot; the animated ring is presentation, not measurement.
void live_dot(ImVec4 color, bool animated = true);

// Draws the workspace/section heading. When action is set it is rendered as a
// primary button on the title line, right-aligned; the return value reports a
// click on that action. Actions stay on the title line only when the label
// fits, otherwise they move below the description.
bool section_heading(const char* title, const char* description = nullptr,
                     const char* action = nullptr, const char* action_tooltip = nullptr);
bool page_heading(const char* title, const char* description = nullptr,
                  const char* action = nullptr, const char* action_tooltip = nullptr);
void badge(const char* label, Tone tone = Tone::neutral, bool live = false);
void empty_state(const char* title, const char* detail, bool spacious = false);

// Inline keyboard-hint chip sized to the current frame height. Pairs with a
// SameLine() button to make shortcuts discoverable without clutter.
void keycap(const char* label);
// Places the next item so that it ends at the right edge of the content area.
void align_right(float width);

// Native initialization owns the font atlas and lifetime of these pointers.
void set_fonts(ImFont* normal, ImFont* mono, ImFont* display = nullptr);
ImFont* monospace();
// Dedicated display face keeps large readings sharp without scaling body text.
void display_text(const char* label, float logical_size = 30.f);

}
