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

    // Accepts live DOS, NT device, SystemRoot and DOS namespace image paths.
    // Returns true when the actual executable icon is ready; false draws the
    // neutral fallback while the bounded background loader resolves the image.
    bool draw(std::wstring_view path);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
