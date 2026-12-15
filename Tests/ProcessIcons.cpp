#include "Dashboard/ProcessIconPath.hpp"
#include "Dashboard/ProcessIcons.hpp"
#include <d3d11.h>
#include <wrl/client.h>
#include <imgui.h>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    using namespace titan::dashboard;
    const auto fail=[](const char* reason){std::cerr<<reason<<'\n';return 1;};
    wchar_t windows[MAX_PATH]{};
    const auto count=GetWindowsDirectoryW(windows,MAX_PATH);
    if(!count||count>=MAX_PATH)return fail("Windows directory unavailable");
    const auto dos=std::wstring(windows,count)+L"\\System32\\notepad.exe";
    const wchar_t drive[]{dos[0],L':',L'\0'};
    std::vector<wchar_t> target(32768);
    if(!QueryDosDeviceW(drive,target.data(),static_cast<DWORD>(target.size())))
        return fail("Windows volume mapping unavailable");
    const std::wstring native=std::wstring(target.data())+dos.substr(2);
    const std::vector<std::wstring> paths{dos,native,L"\\??\\"+dos,L"\\\\?\\"+dos,L"\\SystemRoot\\System32\\notepad.exe"};
    for(const auto& path:paths){
        const auto normalized=detail::normalize_process_icon_path(path);
        if(!normalized||CompareStringOrdinal(normalized->c_str(),-1,dos.c_str(),-1,TRUE)!=CSTR_EQUAL)
            return fail("A live executable path did not resolve to the DOS image");
    }
    for(const auto& path:std::vector<std::wstring>{L"\\\\server\\share\\app.exe",L"\\Device\\Mup\\server\\app.exe",
        L"C:\\app:stream.exe",L"C:\\app.dll",L"relative.exe",L"\\\\?\\UNC\\server\\app.exe",
        L"\\Device\\HarddiskVolume99999999\\app.exe",std::wstring(L"C:\\app\0.exe",11)}){
        if(detail::normalize_process_icon_path(path))return fail("An unsupported icon source was accepted");
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,
        device.GetAddressOf(),nullptr,nullptr)))return fail("WARP device unavailable");
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename=nullptr;
    ImGui::GetIO().DisplaySize={640,480};
    unsigned char* pixels{};int width{},height{};
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);
    bool all_loaded=true;
    {
        ProcessIcons icons(device.Get());
        for(const auto& path:paths){
            bool loaded{};
            for(int frame=0;frame<200&&!loaded;++frame){
                ImGui::NewFrame();ImGui::SetNextWindowSize({400,200});ImGui::Begin("Icon regression");
                loaded=icons.draw(path);
                ImGui::End();ImGui::Render();
                if(!loaded)std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if(!loaded){std::wcerr<<L"Executable icon texture missing: "<<path<<L'\n';all_loaded=false;break;}
        }
        ImGui::NewFrame();ImGui::SetNextWindowSize({400,200});ImGui::Begin("Icon fallback regression");
        const bool real_icon=icons.draw(L"");
        ImGui::End();ImGui::Render();
        bool fallback_texture{};
        for(const auto* list:ImGui::GetDrawData()->CmdLists)
            for(const auto& command:list->CmdBuffer)fallback_texture|=command.GetTexID()!=0;
        if(real_icon||!fallback_texture){std::cerr<<"Missing images need a Windows stock icon, labeled as fallback\n";all_loaded=false;}
    }
    ImGui::DestroyContext();
    if(!all_loaded)return 1;
    std::cout<<"DOS, NT device, DOS namespace and SystemRoot images produced real D3D11 icon textures\n";
    return 0;
}
