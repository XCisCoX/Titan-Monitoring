#pragma once

#include <memory>
#include <string_view>

struct ID3D11Device;

namespace titan::dashboard {

class ProcessIcons {
public:
    explicit ProcessIcons(ID3D11Device* device);
    ~ProcessIcons();

    ProcessIcons(const ProcessIcons&) = delete;
    ProcessIcons& operator=(const ProcessIcons&) = delete;

    // Call while drawing the GUI. Use a trusted live Win32 executable path or an empty view.
    void draw(std::wstring_view path);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
