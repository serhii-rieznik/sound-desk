#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>

namespace {

namespace fs = std::filesystem;

struct Process {
    HANDLE handle;

    ~Process() { CloseHandle(handle); }

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    explicit Process(HANDLE value) : handle(value) {}
};

struct StagingFolder {
    fs::path path;

    ~StagingFolder() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

fs::path local_app_data() {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path))) {
        throw std::runtime_error("Could not find the local app data folder.");
    }
    struct FreePath {
        PWSTR path;
        ~FreePath() { CoTaskMemFree(path); }
    } free_path{path};
    return fs::path(path);
}

std::wstring quoted(const fs::path& path) {
    return L"\"" + path.native() + L"\"";
}

std::wstring player_arguments(const wchar_t* arguments) {
    // The running player can have a different working directory from this launcher.
    int count = 0;
    LPWSTR* paths = CommandLineToArgvW(GetCommandLineW(), &count);
    const std::unique_ptr<LPWSTR, decltype(&LocalFree)> guard(paths, LocalFree);
    if ((paths != nullptr) && (count == 2) && (paths[1][0] != L'\0')) {
        const fs::path path(paths[1]);
        if (path.is_relative()) {
            return quoted(fs::absolute(path));
        }
    }
    return arguments;
}

Process launch(const fs::path& executable, std::wstring arguments, DWORD flags) {
    std::wstring command = quoted(executable) + L" " + arguments;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr,
            &startup, &process) == FALSE) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not start the program");
    }
    CloseHandle(process.hThread);
    return Process(process.hProcess);
}

void unpack(const fs::path& folder) {
    const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(101), RT_RCDATA);
    const HGLOBAL payload = resource == nullptr ? nullptr : LoadResource(nullptr, resource);
    if (payload == nullptr) {
        throw std::runtime_error("The Sound Desk download is missing its app files.");
    }

    const fs::path archive = folder / L"payload.zip";
    std::ofstream output(archive, std::ios::binary);
    output.write(static_cast<const char*>(LockResource(payload)), SizeofResource(nullptr, resource));
    output.close();
    if (output.good() == false) {
        throw std::runtime_error("Could not write the Sound Desk app files to disk.");
    }

    wchar_t system_path[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(system_path, ARRAYSIZE(system_path));
    if ((length == 0) || (length >= ARRAYSIZE(system_path))) {
        throw std::runtime_error("Could not find the Windows system folder.");
    }
    const fs::path tar = fs::path(system_path) / L"tar.exe";
    const auto process = launch(tar, L"-xf " + quoted(archive) + L" -C " + quoted(folder), CREATE_NO_WINDOW);
    DWORD exit_code = 0;
    if ((WaitForSingleObject(process.handle, INFINITE) != WAIT_OBJECT_0) ||
        (GetExitCodeProcess(process.handle, &exit_code) == FALSE) || (exit_code != 0)) {
        throw std::runtime_error("Could not extract the Sound Desk app files.");
    }
    fs::remove(archive);
}

fs::path prepare_player() {
    wchar_t payload_id[65]{};
    if (LoadStringW(nullptr, 102, payload_id, ARRAYSIZE(payload_id)) != 64) {
        throw std::runtime_error("The Sound Desk download has an invalid app version.");
    }

    const fs::path cache = local_app_data() / L"Sound Desk";
    const fs::path installed = cache / payload_id;
    const fs::path player = installed / L"SoundDesk.exe";
    if (fs::is_regular_file(player)) {
        return player;
    }

    // Serialize extraction and repair so simultaneous launches never move a newly repaired cache.
    const std::wstring name = std::wstring(L"Local\\SoundDesk-") + payload_id;
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str());
    if (mutex == nullptr) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not lock the app cache");
    }
    struct ExtractionLock {
        HANDLE mutex;
        ~ExtractionLock() { ReleaseMutex(mutex); CloseHandle(mutex); }
    };
    const DWORD wait = WaitForSingleObject(mutex, INFINITE);
    if ((wait != WAIT_OBJECT_0) && (wait != WAIT_ABANDONED)) {
        const DWORD error = GetLastError();
        CloseHandle(mutex);
        throw std::system_error(static_cast<int>(error), std::system_category(), "Could not wait for app extraction");
    }
    const ExtractionLock lock{mutex};
    if (fs::is_regular_file(player)) {
        return player;
    }

    fs::create_directories(cache);
    GUID id{};
    wchar_t folder_name[39]{};
    if (FAILED(CoCreateGuid(&id)) || (StringFromGUID2(id, folder_name, ARRAYSIZE(folder_name)) == 0)) {
        throw std::runtime_error("Could not create a temporary Sound Desk folder.");
    }
    const fs::path temporary = cache / folder_name;
    if (fs::create_directory(temporary) == false) {
        throw std::runtime_error("Could not create a temporary Sound Desk folder.");
    }
    const StagingFolder staging{temporary};
    unpack(staging.path);
    if (fs::is_regular_file(staging.path / player.filename()) == false) {
        throw std::runtime_error("The Sound Desk download is missing the player.");
    }
    if (fs::is_directory(installed)) {
        fs::rename(installed, cache / (std::wstring(folder_name) + L".incomplete"));
    }
    if (MoveFileExW(staging.path.c_str(), installed.c_str(), MOVEFILE_WRITE_THROUGH) == FALSE) {
        const DWORD error = GetLastError();
        if (fs::is_regular_file(player) == false) {
            throw std::system_error(static_cast<int>(error), std::system_category(), "Could not save the Sound Desk app files");
        }
    }
    return player;
}

}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int) {
    try {
        const auto player = prepare_player();
        const auto process = launch(player, player_arguments(arguments), 0);
        return 0;
    } catch (const std::exception& error) {
        MessageBoxA(nullptr, error.what(), "Sound Desk", MB_OK | MB_ICONERROR);
        return 1;
    }
}
