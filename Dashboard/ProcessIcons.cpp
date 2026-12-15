#include "ProcessIcons.hpp"
#include "Dashboard/ProcessIconPath.hpp"

#include <windows.h>
#include <d3d11.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace titan::dashboard {
namespace {

using Microsoft::WRL::ComPtr;
constexpr std::size_t cache_limit = 256;
constexpr std::size_t job_limit = 48;
constexpr int icon_size = 32;
using Pixels = std::array<std::uint32_t, icon_size * icon_size>;

std::optional<Pixels> rasterize(HICON icon) {
    if (!icon) return std::nullopt;
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&DeleteDC)>
        dc(CreateCompatibleDC(nullptr), DeleteDC);
    if (!dc) {
        return std::nullopt;
    }

    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(bitmap.bmiHeader);
    bitmap.bmiHeader.biWidth = icon_size;
    bitmap.bmiHeader.biHeight = -icon_size;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    void* memory{};
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&DeleteObject)> dib(
        CreateDIBSection(dc.get(), &bitmap, DIB_RGB_COLORS, &memory, nullptr, 0), DeleteObject);
    if (!dib || !memory) {
        return std::nullopt;
    }
    const auto previous = SelectObject(dc.get(), dib.get());
    if (!previous || previous == HGDI_ERROR) {
        return std::nullopt;
    }
    // Draw twice so both bitmap-mask and alpha icons can produce straight RGBA.
    const auto pixels = static_cast<std::uint32_t*>(memory);
    Pixels black{};
    std::fill_n(pixels, black.size(), 0xFF000000UL);
    const auto drawn_black = DrawIconEx(dc.get(), 0, 0, icon, icon_size, icon_size, 0, nullptr, DI_NORMAL);
    GdiFlush();
    std::copy_n(pixels, black.size(), black.data());
    std::fill_n(pixels, black.size(), 0xFFFFFFFFUL);
    const auto drawn_white = DrawIconEx(dc.get(), 0, 0, icon, icon_size, icon_size, 0, nullptr, DI_NORMAL);
    GdiFlush();
    SelectObject(dc.get(), previous);
    if (!drawn_black || !drawn_white) {
        return std::nullopt;
    }

    const auto channel = [](std::uint32_t pixel, unsigned shift) {
        return static_cast<int>((pixel >> shift) & 0xFF);
    };
    bool visible = false;
    for (std::size_t i = 0; i < black.size(); ++i) {
        const auto w = pixels[i];
        const auto b = black[i];
        const auto blue = channel(b, 0);
        const auto green = channel(b, 8);
        const auto red = channel(b, 16);
        const auto uncovered = (channel(w, 0) - blue + channel(w, 8) - green + channel(w, 16) - red) / 3;
        const auto alpha = 255 - std::clamp(uncovered, 0, 255);
        if (alpha == 0) {
            black[i] = 0;
            continue;
        }
        visible = true;
        const auto straight = [alpha](int value) {
            return static_cast<std::uint32_t>(std::min(255, (value * 255 + alpha / 2) / alpha));
        };
        black[i] = (static_cast<std::uint32_t>(alpha) << 24) |
                   (straight(blue) << 16) | (straight(green) << 8) | straight(red);
    }
    return visible ? std::optional<Pixels>(black) : std::nullopt;
}

std::optional<Pixels> extract(std::wstring_view source) {
    const auto path=detail::normalize_process_icon_path(source);
    if(!path)return std::nullopt;
    const wchar_t root[]{(*path)[0],L':',L'\\',L'\0'};
    if(GetDriveTypeW(root)!=DRIVE_FIXED)return std::nullopt;
    HICON handle{};
    const auto count=ExtractIconExW(path->c_str(),0,&handle,nullptr,1);
    const std::unique_ptr<std::remove_pointer_t<HICON>,decltype(&DestroyIcon)> icon(handle,DestroyIcon);
    return count==1?rasterize(icon.get()):std::nullopt;
}

std::optional<Pixels> application_fallback() {
    SHSTOCKICONINFO info{};
    info.cbSize=sizeof(info);
    if(FAILED(SHGetStockIconInfo(SIID_APPLICATION,SHGSI_ICON|SHGSI_LARGEICON,&info)))return std::nullopt;
    const std::unique_ptr<std::remove_pointer_t<HICON>,decltype(&DestroyIcon)> icon(info.hIcon,DestroyIcon);
    return rasterize(icon.get());
}

ComPtr<ID3D11ShaderResourceView> make_texture(ID3D11Device* device, const Pixels& pixels) {
    D3D11_TEXTURE2D_DESC description{};
    description.Width = icon_size;
    description.Height = icon_size;
    description.MipLevels = description.ArraySize = 1;
    description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_IMMUTABLE;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), icon_size * sizeof(std::uint32_t), 0};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (SUCCEEDED(device->CreateTexture2D(&description, &data, texture.GetAddressOf()))) {
        device->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf());
    }
    return view;
}

void draw_fallback(float size) {
    const auto p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    auto* painter = ImGui::GetWindowDrawList();
    const auto border = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    painter->AddRect(ImVec2(p.x + size * 0.1f, p.y + size * 0.2f),
                     ImVec2(p.x + size * 0.9f, p.y + size * 0.82f), border, 2.0f);
    painter->AddLine(ImVec2(p.x + size * 0.12f, p.y + size * 0.4f),
                     ImVec2(p.x + size * 0.89f, p.y + size * 0.4f), border);
}

}

struct ProcessIcons::State {
    struct Entry {
        ComPtr<ID3D11ShaderResourceView> texture;
        std::uint64_t used{};
        bool pending{};
    };

    struct Result {
        std::wstring path;
        std::optional<Pixels> pixels;
    };

    explicit State(ID3D11Device* source)
        : device(source), worker([this](std::stop_token stop) { load(stop); }) {}

    void load(std::stop_token stop) {
        auto fallback=application_fallback();
        std::unique_lock lock(mutex);
        results.push_back({{},std::move(fallback)});
        while (available.wait(lock, stop, [&] { return !jobs.empty(); }) && !stop.stop_requested()) {
            auto path = std::move(jobs.front());
            jobs.pop_front();
            lock.unlock();
            auto pixels = extract(path);
            lock.lock();
            results.push_back({std::move(path), std::move(pixels)});
        }
    }

    ComPtr<ID3D11ShaderResourceView> lookup(std::wstring_view path) {
        const auto frame_number = ImGui::GetFrameCount();
        if (frame_number != frame) {
            frame = frame_number;
            retired.clear();
            std::deque<Result> complete;
            {
                std::scoped_lock lock(mutex);
                complete.swap(results);
            }
            for (auto& result : complete) {
                if(result.path.empty()){
                    if(result.pixels)fallback=make_texture(device.Get(),*result.pixels);
                    continue;
                }
                --in_flight;
                if (auto it = cache.find(result.path); it != cache.end()) {
                    if (result.pixels) {
                        it->second.texture = make_texture(device.Get(), *result.pixels);
                    }
                    it->second.pending = false;
                }
            }
        }
        if (!detail::process_icon_path_candidate(path)) {
            return {};
        }
        std::wstring key(path);
        if (auto it = cache.find(key); it != cache.end()) {
            it->second.used = ++sequence;
            return it->second.texture;
        }
        if (in_flight >= job_limit) {
            return {};
        }
        if (cache.size() >= cache_limit) {
            auto victim = std::ranges::min_element(cache, [](const auto& a, const auto& b) {
                if (a.second.pending != b.second.pending) {
                    return !a.second.pending;
                }
                return a.second.used < b.second.used;
            });
            if (victim == cache.end() || victim->second.pending) {
                return {};
            }
            retired.push_back(std::move(victim->second.texture));
            cache.erase(victim);
        }
        cache.emplace(key, Entry{nullptr, ++sequence, true});
        {
            std::scoped_lock lock(mutex);
            jobs.push_back(std::move(key));
        }
        ++in_flight;
        available.notify_one();
        return {};
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11ShaderResourceView> fallback;
    std::unordered_map<std::wstring, Entry> cache;
    std::vector<ComPtr<ID3D11ShaderResourceView>> retired;
    std::uint64_t sequence{};
    std::size_t in_flight{};
    int frame{-1};
    std::mutex mutex;
    std::condition_variable_any available;
    std::deque<std::wstring> jobs;
    std::deque<Result> results;
    std::jthread worker;
};

ProcessIcons::ProcessIcons(ID3D11Device* device)
    : state_(device ? std::make_unique<State>(device) : nullptr) {}

ProcessIcons::~ProcessIcons() = default;

bool ProcessIcons::draw(std::wstring_view path) {
    const auto size = ImGui::GetTextLineHeight();
    if (auto view = state_ ? state_->lookup(path) : nullptr) {
        ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(view.Get())), ImVec2(size, size));
        return true;
    } else {
        if(state_&&state_->fallback){
            ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(state_->fallback.Get())),ImVec2(size,size));
        }else draw_fallback(size);
        return false;
    }
}

}
