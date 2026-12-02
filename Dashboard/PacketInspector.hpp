#pragma once

#include "Dashboard/ProcessActions.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace titan::dashboard {

struct PacketTarget {
    ProcessIdentity identity;
    std::string label;
};

class PacketInspector {
public:
    PacketInspector();
    ~PacketInspector();
    void open(PacketTarget target, int initial_seconds = 0);
    void open_file(std::filesystem::path file, std::uint32_t initial_frame = 0);
    void close();
    bool file_has_frames() const;
    bool frame_has_authenticated_data() const;
    bool live_has_payloads() const;
    bool draw(HWND owner);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}
