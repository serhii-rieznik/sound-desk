#pragma once

#include "App.xaml.g.h"

namespace winrt::SoundDesk::implementation {

struct App : AppT<App> {
    void OnLaunched(const Microsoft::UI::Xaml::LaunchActivatedEventArgs& args);

private:
    Microsoft::UI::Xaml::Window _window{nullptr};
};

}
