#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"

#include <appmodel.h>
#include <shellapi.h>
#include <filesystem>

namespace winrt::SoundDesk::implementation {
namespace {

std::wstring launch_path(const Microsoft::UI::Xaml::LaunchActivatedEventArgs& args) {
    using namespace Microsoft::Windows::AppLifecycle;
    UINT32 package_name_length = 0;
    const bool unpackaged = (GetCurrentPackageFullName(&package_name_length, nullptr) == APPMODEL_ERROR_NO_PACKAGE);
    const auto activation = unpackaged ? AppActivationArguments{ nullptr } : AppInstance::GetCurrent().GetActivatedEventArgs();

    if ((activation != nullptr) && (activation.Kind() == ExtendedActivationKind::File)) {
        const auto files = activation.Data().as<Windows::ApplicationModel::Activation::IFileActivatedEventArgs>().Files();
        if (files.Size() > 0) {
            return files.GetAt(0).Path().c_str();
        }
        return {};
    }

    hstring arguments = unpackaged ? hstring{} : args.Arguments();
    if ((activation != nullptr) && arguments.empty() && (activation.Kind() == ExtendedActivationKind::Launch)) {
        const auto launch = activation.Data().try_as<Windows::ApplicationModel::Activation::ILaunchActivatedEventArgs>();
        if (launch != nullptr) {
            arguments = launch.Arguments();
        }
    }
    const std::wstring command = arguments.empty() ? GetCommandLineW() : L"SoundDesk.exe " + std::wstring(arguments);
    int count = 0;
    std::wstring file;
    LPWSTR* paths = CommandLineToArgvW(command.c_str(), &count);
    if (paths != nullptr) {
        if (count > 1) {
            std::filesystem::path path(paths[1]);
            if (unpackaged && (path.empty() == false) && (path.is_absolute() == false)) {
                std::error_code error;
                path = std::filesystem::absolute(path, error);
            }
            if (path.is_absolute()) {
                file = path.native();
            }
        }
        LocalFree(paths);
    }
    return file;
}

}

void App::OnLaunched(const Microsoft::UI::Xaml::LaunchActivatedEventArgs& args) {
    _window = *make_self<MainWindow>(launch_path(args));
    _window.Activate();
}

}
