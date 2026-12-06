#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"

#include <shellapi.h>
#include <filesystem>

namespace winrt::SoundDesk::implementation {

void App::OnLaunched(const Microsoft::UI::Xaml::LaunchActivatedEventArgs& args) {
    using namespace Microsoft::Windows::AppLifecycle;
    const auto activation = AppInstance::GetCurrent().GetActivatedEventArgs();
    const auto window = make_self<MainWindow>();
    _window = *window;
    _window.Activate();

    if ((activation != nullptr) && (activation.Kind() == ExtendedActivationKind::File)) {
        const auto files = activation.Data().as<Windows::ApplicationModel::Activation::IFileActivatedEventArgs>().Files();
        if (files.Size() > 0) {
            window->open_file(files.GetAt(0).Path().c_str());
        }
        return;
    }

    hstring arguments = args.Arguments();
    if ((activation != nullptr) && arguments.empty() && (activation.Kind() == ExtendedActivationKind::Launch)) {
        const auto launch = activation.Data().try_as<Windows::ApplicationModel::Activation::ILaunchActivatedEventArgs>();
        if (launch != nullptr) {
            arguments = launch.Arguments();
        }
    }
    const std::wstring command = arguments.empty() ? GetCommandLineW() : L"SoundDesk.exe " + std::wstring(arguments);
    int count = 0;
    LPWSTR* paths = CommandLineToArgvW(command.c_str(), &count);
    if (paths != nullptr) {
        if ((count > 1) && std::filesystem::path(paths[1]).is_absolute()) {
            window->open_file(paths[1]);
        }
        LocalFree(paths);
    }
}

}
