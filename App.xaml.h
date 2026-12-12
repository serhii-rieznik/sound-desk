#pragma once

#include "App.xaml.g.h"

namespace winrt::SoundDesk::implementation {

struct Startup;

struct App : AppT<App> {
    explicit App(std::shared_ptr<Startup> startup) : _startup(std::move(startup)) {}
    void OnLaunched(const Microsoft::UI::Xaml::LaunchActivatedEventArgs& args);

private:
    std::shared_ptr<Startup> _startup;
    Microsoft::UI::Xaml::Window _window{nullptr};
};

}
