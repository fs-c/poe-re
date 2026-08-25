#pragma once

#include <functional>

#include "gui/inspector.hpp"


#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace gui {

struct HostOptions {
    HINSTANCE instance = nullptr;
    const wchar_t* class_name = L"poe-gui";
    const wchar_t* window_title = L"poe-gui";
    std::function<void()> on_frame;
};

int run_host(Inspector& inspector, const HostOptions& opt);

}  // namespace gui
