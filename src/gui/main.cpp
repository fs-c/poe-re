#include "gui/host.hpp"
#include "gui/inspector.hpp"

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
    gui::Inspector inspector;
    gui::HostOptions opt;
    opt.instance = instance;
    opt.class_name = L"poe-gui";
    opt.window_title = L"poe-gui";
    return gui::run_host(inspector, opt);
}
