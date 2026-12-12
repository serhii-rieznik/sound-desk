#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"

#include <appmodel.h>
#include <shellapi.h>
#include <filesystem>

using namespace winrt;
using namespace Microsoft::Windows::AppLifecycle;

namespace winrt::SoundDesk::implementation {
namespace {

std::wstring command_path(const wchar_t* command) {
    int count = 0;
    LPWSTR* paths = CommandLineToArgvW(command, &count);
    if (paths == nullptr) {
        return {};
    }
    const std::unique_ptr<LPWSTR, decltype(&LocalFree)> guard(paths, LocalFree);
    if (count < 2) {
        return {};
    }
    std::filesystem::path path(paths[1]);
    if (path.empty() || (path.native().front() == L'-')) {
        return {};
    }
    if (path.is_relative()) {
        std::error_code error;
        path = std::filesystem::absolute(path, error);
    }
    return path.is_absolute() ? path.native() : std::wstring{};
}

std::wstring activation_path(const AppActivationArguments& args) {
    if (args.Kind() == ExtendedActivationKind::File) {
        const auto files = args.Data().as<Windows::ApplicationModel::Activation::IFileActivatedEventArgs>().Files();
        if (files.Size() > 0) {
            return files.GetAt(0).Path().c_str();
        }
    } else if (args.Kind() == ExtendedActivationKind::Launch) {
        const auto launch = args.Data().try_as<Windows::ApplicationModel::Activation::ILaunchActivatedEventArgs>();
        if (launch && (launch.Arguments().empty() == false)) {
            UINT32 length = 0;
            if (GetCurrentPackageFullName(&length, nullptr) == APPMODEL_ERROR_NO_PACKAGE) {
                return command_path(launch.Arguments().c_str());
            }
            return command_path((L"SoundDesk.exe " + std::wstring(launch.Arguments())).c_str());
        }
    }
    return {};
}

void redirect_to(const AppInstance& instance, const AppActivationArguments& args) {
    AllowSetForegroundWindow(instance.ProcessId());
    const auto redirect = instance.RedirectActivationToAsync(args);
    const handle complete{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    check_bool(complete.get() != nullptr);
    redirect.Completed([event = complete.get()](auto&&, auto&&) { SetEvent(event); });
    DWORD index = 0;
    HANDLE event = complete.get();
    check_hresult(CoWaitForMultipleHandles(COWAIT_DISPATCH_CALLS | COWAIT_DISPATCH_WINDOW_MESSAGES, INFINITE, 1, &event, &index));
    redirect.GetResults();
}

}

void Startup::notify() {
    std::lock_guard lock(mutex);
    if (changed) {
        changed();
    }
}

void Startup::redirect(std::wstring path) {
    std::lock_guard lock(mutex);
    if (activate) {
        activate(std::move(path));
    } else if (path.empty() == false) {
        pending = std::move(path);
    }
}

void App::OnLaunched(const Microsoft::UI::Xaml::LaunchActivatedEventArgs&) {
    _window = Microsoft::UI::Xaml::Window();
    _window.Title(L"Sound Desk");
    const auto view = make_self<MainWindow>(std::move(_startup));
    _window.Content(*view);
    view->attach(_window);
    _window.Activate();
}

}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) try {
    using namespace winrt::SoundDesk::implementation;
    init_apartment(apartment_type::single_threaded);
    const auto startup = std::make_shared<Startup>();
    const auto current = AppInstance::GetCurrent();
    const auto activated = current.Activated(auto_revoke, [startup](auto&&, const AppActivationArguments& args) {
        startup->redirect(activation_path(args));
    });
    const auto instance = AppInstance::FindOrRegisterForKey(L"SoundDesk");
    if (instance.IsCurrent() == false) {
        redirect_to(instance, current.GetActivatedEventArgs());
        return 0;
    }

    auto path = command_path(GetCommandLineW());
    if (path.empty()) {
        UINT32 length = 0;
        if (GetCurrentPackageFullName(&length, nullptr) != APPMODEL_ERROR_NO_PACKAGE) {
            path = activation_path(current.GetActivatedEventArgs());
        }
    }
    startup->player.visualize(false);
    if (path.empty() == false) {
        startup->open(std::move(path));
    }
    Microsoft::UI::Xaml::Application::Start([&](auto&&) { make<App>(startup); });
    return 0;
} catch (const hresult_error& error) {
    MessageBoxW(nullptr, error.message().c_str(), L"Sound Desk", MB_OK | MB_ICONERROR);
    return 1;
}
