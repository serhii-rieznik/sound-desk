#include "pch.h"
#include "MainWindow.xaml.h"
#include "MainWindow.g.cpp"

#include <dwmapi.h>
#include <microsoft.ui.xaml.window.h>
#include <shlobj.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.System.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <memory>
#include <type_traits>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
using namespace Windows::Foundation;
using namespace Windows::ApplicationModel::DataTransfer;

namespace winrt::SoundDesk::implementation {
namespace {

constexpr double plot_left = 31;
constexpr double plot_right = 16;
constexpr double plot_top = 6;
constexpr double plot_bottom = 24;

std::wstring time_text(double seconds) {
    const auto time = static_cast<int64_t>(std::max(seconds, 0.));
    if (time >= 3600) {
        return std::format(L"{}:{:02}:{:02}", time / 3600, time / 60 % 60, time % 60);
    }
    return std::format(L"{}:{:02}", time / 60, time % 60);
}

std::wstring ruler_text(double seconds, double step) {
    if (step < 0.1) {
        return std::format(L"{:.3f}s", seconds);
    }
    if (step < 1) {
        return std::format(L"{:.1f}s", seconds);
    }
    return time_text(seconds);
}

void set_text(const TextBlock& text, std::wstring_view value) {
    if (text.Text() != value) {
        text.Text(hstring(value));
    }
}

std::wstring media_details(const sounddesk::MediaInfo& info) {
    std::wstring codec = info.codec;
    for (auto& character : codec) {
        character = towupper(character);
    }
    if (info.sampling_rate == 0) {
        return codec;
    }
    const auto rate = info.sampling_rate % 1000 == 0
        ? std::format(L"{} kHz", info.sampling_rate / 1000)
        : std::format(L"{:g} kHz", static_cast<double>(info.sampling_rate) / 1000);
    const auto channels = info.channels == 1 ? L"Mono" : info.channels == 2 ? L"Stereo"
        : std::format(L"{} channels", info.channels);
    return std::format(L"{}  ·  {}  ·  {}", codec, rate, channels);
}

std::wstring_view state_text(sounddesk::PlaybackState state) {
    using enum sounddesk::PlaybackState;
    switch (state) {
    case opening: return L"Opening…";
    case buffering: return L"Buffering…";
    case playing: return L"Playing";
    case paused: return L"Paused";
    case waiting_for_output: return L"Waiting for an audio output";
    case ended: return L"Finished";
    default: return {};
    }
}

}

MainWindow::MainWindow() : MainWindow(std::make_shared<Startup>()) {}

MainWindow::MainWindow(std::shared_ptr<Startup> startup)
    : _startup(std::move(startup)), _player(_startup->player), _waveform(_startup->waveform), _ui_error(_startup->error) {
    InitializeComponent();
}

void MainWindow::attach(const Window& window) {
    check_hresult(window.as<IWindowNative>()->get_WindowHandle(&_hwnd));
    _app_window = window.AppWindow();
    update_icons();
    const auto scale = GetDpiForWindow(_hwnd) / 96.0;
    _app_window.Resize({static_cast<int>(900 * scale), static_cast<int>(570 * scale)});
    Root().ActualThemeChanged([this](auto&&, auto&&) { update_colors(); });
    update_colors();
    Root().Loaded([this](auto&&, auto&&) {
        const auto root = Root().XamlRoot();
        const auto update_stroke = [this](const Microsoft::UI::Xaml::XamlRoot& source, const XamlRootChangedEventArgs&) {
            update_icons();
            const double thickness = 1.0 / source.RasterizationScale();
            WaveformLeft().StrokeThickness(thickness);
            WaveformRight().StrokeThickness(thickness);
        };
        update_stroke(root, nullptr);
        _waveform_scale_changed = root.Changed(auto_revoke, update_stroke);
    });
    const auto handle_space = [this](const IInspectable&, const Input::KeyRoutedEventArgs& args) {
        using Windows::System::VirtualKey;
        using Windows::UI::Core::CoreVirtualKeyStates;
        if (args.Key() != VirtualKey::Space) {
            return;
        }
        const auto key_down = [](VirtualKey key) {
            const auto state = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(key);
            return (state & CoreVirtualKeyStates::Down) == CoreVirtualKeyStates::Down;
        };
        if (key_down(VirtualKey::Menu) || key_down(VirtualKey::Shift)) {
            return;
        }
        // Handle Space before the focused button can consume it.
        args.Handled(true);
        const auto status = args.KeyStatus();
        if ((status.WasKeyDown == false) && (status.IsKeyReleased == false)) {
            toggle_playback();
        }
    };
    Root().PreviewKeyDown(handle_space);
    Root().PreviewKeyUp(handle_space);

    using namespace std::chrono_literals;
    WaveformLeft().Points(PointCollection{});
    WaveformRight().Points(PointCollection{});
    _timer = DispatcherQueue().CreateTimer();
    _timer.Interval(33ms);
    _timer.Tick([this](auto&&, auto&&) { animate(); });

    _seek_timer = DispatcherQueue().CreateTimer();
    _seek_timer.Interval(120ms);
    _seek_timer.IsRepeating(false);
    const auto finish_slider_seek = [this](auto&&, auto&&) {
        if ((_seek_pending == false) || _plot_pointer.has_value()) {
            return;
        }
        _seek_timer.Stop();
        commit_seek(_seek_position);
        _seek_pending = false;
        refresh();
    };
    _seek_timer.Tick(finish_slider_seek);
    Seek().AddHandler(UIElement::PointerReleasedEvent(), box_value(Input::PointerEventHandler{finish_slider_seek}), true);
    _window_changed = _app_window.Changed([this](auto&&, auto&&) { update_visibility(); });
    _app_window.Closing([this](auto&&, const Microsoft::UI::Windowing::AppWindowClosingEventArgs& args) {
        args.Cancel(confirm_discard() == false);
    });
    window.Activated([this](auto&&, auto&&) { update_visibility(); });
    window.Closed([this](auto&&, auto&&) {
        _closed = true;
        reset_editor();
        ++_file_request;
        _timer.Stop();
        _seek_timer.Stop();
        _app_window.Changed(_window_changed);
        _waveform_scale_changed.revoke();
    });

    std::lock_guard lock(_startup->mutex);
    _startup->changed = refresh_callback();
    _startup->activate = [weak = get_weak(), queue = DispatcherQueue()](std::wstring path) {
        queue.TryEnqueue([weak, path = std::move(path)]() mutable {
            if (const auto window = weak.get(); window && (window->_closed == false)) {
                if (IsIconic(window->_hwnd)) {
                    ShowWindow(window->_hwnd, SW_RESTORE);
                }
                if (IsWindowEnabled(window->_hwnd) == FALSE) {
                    SetForegroundWindow(GetLastActivePopup(window->_hwnd));
                    return;
                }
                SetForegroundWindow(window->_hwnd);
                if (path.empty() == false) {
                    window->open_file(std::move(path));
                }
            }
        });
    };
    if (_startup->pending.empty() == false) {
        _startup->activate(std::move(_startup->pending));
    }
}

void MainWindow::open_file(std::wstring path) {
    if (confirm_discard() == false) {
        return;
    }
    reset_editor();
    ++_file_request;
    FileActions().Flyout().Hide();
    _ui_error.clear();
    _seek_timer.Stop();
    _seek_pending = false;
    _plot_pointer.reset();
    Plot().ReleasePointerCaptures();
    _startup->open(std::move(path));
    refresh();
}

void Startup::open(std::wstring path) {
    try {
        player.open(path);
        waveform.open(std::move(path));
    } catch (const std::exception&) {
        error = L"Could not start playback.";
    }
}

void MainWindow::choose_file() {
    _ui_error.clear();
    refresh();
    try {
        const auto dialog = create_instance<IFileOpenDialog>(CLSID_FileOpenDialog);
        check_hresult(dialog->SetTitle(L"Open audio or video"));
        check_hresult(dialog->SetOptions(FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM));
        const COMDLG_FILTERSPEC types[]{{L"All files", L"*.*"},
            {L"Common audio and video files", L"*.wav;*.mp3;*.aac;*.mpa;*.mp2;*.flac;*.m4a;*.opus;*.ogg;*.aiff;*.wma;*.mp4;*.mov;*.mkv;*.webm"}};
        check_hresult(dialog->SetFileTypes(static_cast<UINT>(std::size(types)), types));
        const HRESULT result = dialog->Show(_hwnd);
        if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            return;
        }
        check_hresult(result);
        com_ptr<IShellItem> file;
        check_hresult(dialog->GetResult(file.put()));
        LPWSTR path = nullptr;
        check_hresult(file->GetDisplayName(SIGDN_FILESYSPATH, &path));
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(path, CoTaskMemFree);
        open_file(path);
    } catch (const hresult_error& error) {
        _ui_error = error.message().c_str();
        refresh();
    }
}

void MainWindow::open_click(const IInspectable&, const RoutedEventArgs&) { choose_file(); }

fire_and_forget MainWindow::file_action(const IInspectable& sender, const RoutedEventArgs&) {
    auto path = _player.file_path();
    if (path.empty() || (FileActions().IsEnabled() == false)) {
        co_return;
    }
    const bool choose_app = sender == OpenWith();
    const auto request = _file_request;
    const auto weak = get_weak();
    const auto queue = DispatcherQueue();

    // Resolving a cloud or network path can block even when the file is already playing.
    co_await resume_background();
    PIDLIST_ABSOLUTE item = nullptr;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    HRESULT result = S_OK;
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        result = HRESULT_FROM_WIN32(GetLastError());
    } else if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        result = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    } else if (choose_app == false) {
        result = SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr);
    }

    using ShellItem = std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, decltype(&ILFree)>;
    queue.TryEnqueue([weak, request, path = std::move(path), item = ShellItem(item, ILFree), result]() mutable {
        const auto window = weak.get();
        if ((window == nullptr) || window->_closed || (window->_file_request != request)) {
            return;
        }
        if (SUCCEEDED(result)) {
            if (item != nullptr) {
                result = SHOpenFolderAndSelectItems(item.get(), 0, nullptr, 0);
            } else {
                const OPENASINFO info{path.c_str(), nullptr, OAIF_EXEC};
                result = SHOpenWithDialog(window->_hwnd, &info);
            }
            if (window->_closed || (window->_file_request != request)) {
                return;
            }
        }
        window->_ui_error.clear();
        if (FAILED(result) && (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) && (result != E_ABORT)) {
            window->_ui_error = hresult_error(result).message().c_str();
        }
        window->refresh();
    });
}

void MainWindow::open_shortcut(const Input::KeyboardAccelerator&, const Input::KeyboardAcceleratorInvokedEventArgs& args) {
    args.Handled(true);
    choose_file();
}

void MainWindow::play_click(const IInspectable&, const RoutedEventArgs&) { toggle_playback(); }

void MainWindow::toggle_playback() {
    _ui_error.clear();
    if (_audition) {
        stop_audition();
        return;
    }
    if ((_history.empty() == false) && (_player.snapshot().state == sounddesk::PlaybackState::ended)) {
        display_revision(0, true);
    } else {
        _player.toggle();
    }
}

void MainWindow::loop_changed(const IInspectable&, const RoutedEventArgs&) {
    _player.loop(LoopButton().IsChecked().Value());
}

void MainWindow::mute_click(const IInspectable&, const RoutedEventArgs&) {
    const double current = VolumeSlider().Value();
    if (current > 0) {
        _mute_restore = current;
        VolumeSlider().Value(0);
    } else {
        VolumeSlider().Value(_mute_restore);
    }
}

void MainWindow::volume_changed(const IInspectable&, const Primitives::RangeBaseValueChangedEventArgs& args) {
    _player.volume(static_cast<float>(args.NewValue() / 100));
    if (const auto glyph = VolumeGlyph()) {
        glyph.Glyph(args.NewValue() == 0 ? L"\uE74F" : L"\uE767");
        Automation::AutomationProperties::SetName(MuteButton(), args.NewValue() == 0 ? L"Unmute" : L"Mute");
    }
}

void MainWindow::seek_changed(const IInspectable&, const Primitives::RangeBaseValueChangedEventArgs& args) {
    if ((_updating_seek == false) && (_seek_timer != nullptr)) {
        _seek_position = args.NewValue();
        _seek_pending = true;
        _seek_timer.Stop();
        _seek_timer.Start();
        update_timeline(_seek_position);
    }
}

void MainWindow::switch_plot(const IInspectable&, const RoutedEventArgs&) {
    using namespace std::chrono_literals;
    if (_plot_pointer.has_value()) {
        _plot_pointer.reset();
        _selection_anchor.reset();
        _seek_pending = false;
        Plot().ReleasePointerCaptures();
    }
    _show_spectrum = _show_spectrum == false;
    if (SpectrumLayer() == nullptr) {
        FindName(L"SpectrumLayer");
        SpectrumFill().Points(PointCollection{});
        SpectrumLine().Points(PointCollection{});
    }
    _timer.Interval(_show_spectrum ? 40ms : 33ms);
    SpectrumLayer().Visibility(_show_spectrum ? Visibility::Visible : Visibility::Collapsed);
    WaveformLayer().Visibility(_show_spectrum ? Visibility::Collapsed : Visibility::Visible);
    PlotUnits().Visibility(_show_spectrum ? Visibility::Visible : Visibility::Collapsed);
    PlotTitle().Text(_show_spectrum ? L"Spectrum" : L"Waveform");
    update_editor();
    ViewButton().Content(box_value(_show_spectrum ? L"Show waveform" : L"Show spectrum"));
    Automation::AutomationProperties::SetName(Plot(), _show_spectrum
        ? L"Live frequency spectrum" : L"Waveform timeline. Select a position to seek.");
    draw_axes();
    if (_show_spectrum) {
        draw_spectrum();
    } else {
        draw_waveform();
    }
    refresh();
}

void MainWindow::plot_pressed(const IInspectable&, const Input::PointerRoutedEventArgs& args) {
    if (_show_spectrum || (_duration <= 0) || _plot_pointer.has_value() ||
        (Plot().ActualWidth() <= plot_left + plot_right)) {
        return;
    }
    const auto point = args.GetCurrentPoint(Plot());
    if ((point.PointerDeviceType() == Microsoft::UI::Input::PointerDeviceType::Mouse) &&
        (point.Properties().IsLeftButtonPressed() == false)) {
        return;
    }
    if (Plot().CapturePointer(args.Pointer())) {
        _seek_timer.Stop();
        _seek_pending = false;
        _plot_pointer = args.Pointer().PointerId();
        const bool shift = (args.KeyModifiers() & Windows::System::VirtualKeyModifiers::Shift) != Windows::System::VirtualKeyModifiers::None;
        if (shift && (_editing == false) && EditButton().IsEnabled()) {
            show_editor(true);
        }
        if (_editing && ((_job == nullptr) || _history.empty())) {
            stop_audition();
            const auto frame = _view.first + static_cast<uint64_t>(std::llround(plot_fraction(point.Position().X) * _view.size()));
            const double tolerance = 7. * _view.size() / (Plot().ActualWidth() - plot_left - plot_right);
            const double start_distance = std::abs(static_cast<double>(frame) - _selection.first);
            const double end_distance = std::abs(static_cast<double>(frame) - _selection.end);
            if ((_selection.size() > 0) && (start_distance <= tolerance) && (start_distance <= end_distance)) {
                _selection_anchor = _selection.end;
            } else if ((_selection.size() > 0) && (end_distance <= tolerance)) {
                _selection_anchor = _selection.first;
            } else {
                _selection_anchor = frame;
            }
        }
        move_plot_pointer(point.Position().X);
        args.Handled(true);
    }
}

void MainWindow::plot_moved(const IInspectable&, const Input::PointerRoutedEventArgs& args) {
    if (_plot_pointer == args.Pointer().PointerId()) {
        move_plot_pointer(args.GetCurrentPoint(Plot()).Position().X);
        args.Handled(true);
    }
}

void MainWindow::plot_released(const IInspectable&, const Input::PointerRoutedEventArgs& args) {
    if (_plot_pointer == args.Pointer().PointerId()) {
        const double x = args.GetCurrentPoint(Plot()).Position().X;
        move_plot_pointer(x);
        const bool selection = _selection_anchor && (_selection.size() > 0);
        _selection_anchor.reset();
        _plot_pointer.reset();
        _seek_pending = false;
        Plot().ReleasePointerCapture(args.Pointer());
        if (selection == false) {
            preview_seek(x);
            commit_seek(_seek_position);
            _seek_pending = false;
        }
        refresh();
        args.Handled(true);
    }
}

void MainWindow::plot_capture_lost(const IInspectable&, const Input::PointerRoutedEventArgs& args) {
    if (_plot_pointer == args.Pointer().PointerId()) {
        _plot_pointer.reset();
        _selection_anchor.reset();
        _seek_pending = false;
        refresh();
    }
}

void MainWindow::commit_seek(double position) {
    _ui_error.clear();
    if (_audition) {
        _audition = false;
        display_revision(position, _resume);
        return;
    }
    if (_history.empty() == false) {
        display_revision(position, _player.snapshot().wants_playback);
        return;
    }
    const auto waveform = _waveform.snapshot();
    _player.seek(position, waveform ? waveform->seek_index : nullptr);
}

void MainWindow::preview_seek(double x) {
    const double width = Plot().ActualWidth() - plot_left - plot_right;
    if (width > 0) {
        _seek_position = _editing ? (_view.first + plot_fraction(x) * _view.size()) / sounddesk::output_rate
                                  : plot_fraction(x) * _duration;
        _seek_pending = true;
        update_timeline(_seek_position);
    }
}

void MainWindow::drag_over(const IInspectable&, const DragEventArgs& args) {
    if (args.DataView().Contains(StandardDataFormats::StorageItems())) {
        args.AcceptedOperation(DataPackageOperation::Copy);
    }
}

fire_and_forget MainWindow::drop_file(const IInspectable&, DragEventArgs args) {
    const auto lifetime = get_strong();
    const auto deferral = args.GetDeferral();
    const auto request = ++_file_request;
    try {
        if (args.DataView().Contains(StandardDataFormats::StorageItems())) {
            const auto files = co_await args.DataView().GetStorageItemsAsync();
            if ((request == _file_request) && (files.Size() > 0)) {
                open_file(files.GetAt(0).Path().c_str());
            }
        }
    } catch (const hresult_error& error) {
        if (request == _file_request) {
            _ui_error = error.message().c_str();
            refresh();
        }
    }
    deferral.Complete();
}

std::function<void()> MainWindow::refresh_callback() {
    const auto queue = Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    return [queue, weak = get_weak(), queued = std::make_shared<std::atomic_bool>(false)] {
        if (queued->exchange(true)) {
            return;
        }
        if (queue.TryEnqueue([weak, queued] {
            queued->store(false);
            if (const auto window = weak.get(); window && (window->_timer != nullptr) && (window->_closed == false)) {
                window->refresh();
            }
        }) == false) {
            queued->store(false);
        }
    };
}

void MainWindow::update_visibility() {
    if ((_closed == false) && (_visible != ((IsWindowVisible(_hwnd) != FALSE) && (IsIconic(_hwnd) == FALSE)))) {
        refresh();
    }
}

void MainWindow::refresh() {
    _visible = (IsWindowVisible(_hwnd) != FALSE) && (IsIconic(_hwnd) == FALSE);
    const auto status = _player.snapshot();
    if (_audition && (status.state == sounddesk::PlaybackState::ended)) {
        stop_audition();
        return;
    }
    const bool playing_on_screen = _visible && (status.state == sounddesk::PlaybackState::playing);
    _player.visualize(_show_spectrum && _visible);
    if (_timer.IsRunning() != playing_on_screen) {
        if (playing_on_screen) {
            _timer.Start();
        } else {
            _timer.Stop();
        }
    }
    const bool session_changed = _session != status.session_id;
    if (session_changed) {
        _session = status.session_id;
        if (_history.empty() && (_editing == false)) {
            _waveform.recheck();
        }
        _levels.fill(0);
        if (_show_spectrum) {
            draw_spectrum();
        }
    }
    update_spectrum(playing_on_screen);

    const auto waveform = _history.empty() ? _waveform.snapshot() : _history[_revision]->waveform();
    const double duration = (waveform != nullptr) && waveform->complete && (waveform->frames > 0)
        ? static_cast<double>(waveform->frames) / sounddesk::output_rate : status.media.duration;
    const bool mono = waveform != nullptr ? waveform->mono : status.media.channels == 1;
    const bool ruler_changed = (_duration != duration) || (_mono_waveform != mono);
    const bool waveform_changed = _waveform_data != waveform;
    _duration = duration;
    _mono_waveform = mono;
    _waveform_data = waveform;
    if (_show_spectrum == false) {
        if (ruler_changed) {
            draw_axes();
        }
        if (waveform_changed || ruler_changed || (session_changed && (waveform == nullptr))) {
            draw_waveform();
        }
    }

    const bool loaded = status.media.title.empty() == false;
    EditButton().IsEnabled((_job == nullptr) && loaded && waveform && waveform->complete && (waveform->frames > 0));
    update_editor();
    LoopButton().IsEnabled(loaded);
    if (FileActions().IsEnabled() != loaded) {
        FileActions().IsEnabled(loaded);
        TrackInfo().ContextFlyout(loaded ? FileActions().Flyout() : nullptr);
    }
    set_text(TrackTitle(), loaded ? std::wstring_view(status.media.title) : L"Open an audio file");
    auto details = loaded ? media_details(status.media) : std::wstring(L"Drop an audio or video file here");
    if (_revision > 0) {
        details += L"  ·  Edited";
    }
    set_text(TrackDetails(), details);
    const auto description = status.error.empty() == false ? std::wstring_view(status.error)
        : _ui_error.empty() == false ? std::wstring_view(_ui_error) : state_text(status.state);
    if (Status().Text() != description) {
        set_text(Status(), description);
        ToolTipService::SetToolTip(Status(), box_value(hstring(description)));
    }
    const bool can_seek = _duration > 0;
    PlayButton().IsEnabled(status.session_id != 0);
    const bool show_pause = status.wants_playback && (status.error.empty());
    const std::wstring_view glyph = show_pause ? L"\uE769" : L"\uE768";
    if (PlayGlyph().Glyph() != glyph) {
        PlayGlyph().Glyph(hstring(glyph));
        Automation::AutomationProperties::SetName(PlayButton(), show_pause ? L"Pause" : L"Play");
    }

    _updating_seek = true;
    Seek().IsEnabled(can_seek);
    Seek().Maximum(can_seek ? _duration : 1.0);
    _updating_seek = false;
    update_timeline(status.position);
    if (ruler_changed) {
        set_text(Duration(), can_seek ? time_text(_duration) : std::wstring(L"—"));
    }
}

void MainWindow::animate() {
    update_spectrum(true);
    update_timeline(_player.position());
}

void MainWindow::update_spectrum(bool playing) {
    const uint64_t previous_session = _frame.session_id;
    const uint64_t previous_sample = _frame.sample_position;
    if (_show_spectrum && _visible && _player.spectrum(_frame)) {
        const auto bands = _analyzer.analyze(_frame);
        const float decay = (playing && (previous_session == _frame.session_id) && (_frame.sample_position >= previous_sample))
            ? std::pow(0.78f, static_cast<float>(_frame.sample_position - previous_sample) / (sounddesk::output_rate / 30.f))
            : 0.f;
        for (size_t band = 0; band < _levels.size(); ++band) {
            _levels[band] = std::max(bands[band], _levels[band] * decay);
        }
        draw_spectrum();
    }
}

void MainWindow::update_timeline(double position) {
    if (_seek_pending) {
        position = std::min(_seek_position, _duration);
    }
    if ((_seek_pending == false) || _plot_pointer.has_value()) {
        _updating_seek = true;
        Seek().Value(std::min(position, _duration));
        _updating_seek = false;
    }
    if (const auto second = static_cast<int64_t>(std::max(position, 0.)); second != _elapsed_second) {
        _elapsed_second = second;
        Elapsed().Text(hstring(time_text(position)));
    }
    if (_show_spectrum == false) {
        update_playhead(position);
    }
}

void MainWindow::update_icons() {
    const UINT dpi = GetDpiForWindow(_hwnd);
    if (dpi == _icon_dpi) {
        return;
    }
    _icon_dpi = dpi;
    const auto set_icon = [this, dpi](Icon& icon, WPARAM kind, int metric) {
        const int size = GetSystemMetricsForDpi(metric, dpi);
        const auto image = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1),
            IMAGE_ICON, size, size, 0));
        if (image != nullptr) {
            SendMessageW(_hwnd, WM_SETICON, kind, reinterpret_cast<LPARAM>(image));
            icon.reset(image);
        }
    };
    set_icon(_small_icon, ICON_SMALL, SM_CXSMICON);
    set_icon(_large_icon, ICON_BIG, SM_CXICON);
}

void MainWindow::update_colors() {
    const BOOL dark = Root().ActualTheme() == ElementTheme::Dark;
    DwmSetWindowAttribute(_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
}

void MainWindow::resize_plot(const IInspectable&, const SizeChangedEventArgs&) {
    update_editor();
    draw_axes();
    if (_show_spectrum) {
        draw_spectrum();
    } else {
        draw_waveform();
        update_playhead(_seek_pending ? _seek_position : _player.position());
    }
}

void MainWindow::draw_axes() {
    const double width = Plot().ActualWidth() - plot_left - plot_right;
    const double height = Plot().ActualHeight() - plot_top - plot_bottom;
    const bool show_playhead = (_show_spectrum == false) && (_duration > 0) && (width > 0) && (height > 0);
    Playhead().Visibility(show_playhead ? Visibility::Visible : Visibility::Collapsed);
    if (show_playhead) {
        Canvas::SetTop(Playhead(), plot_top);
        PlayheadLine().Y2(height);
    }
    if ((width <= 0) || (height <= 0)) {
        return;
    }
    const auto children = Axes().Children();
    children.Clear();
    const auto resources = Application::Current().Resources();
    const auto line_style = resources.Lookup(box_value(L"PlotGridLineStyle")).as<Microsoft::UI::Xaml::Style>();
    const auto label_style = resources.Lookup(box_value(L"PlotAxisLabelStyle")).as<Microsoft::UI::Xaml::Style>();
    auto grid_line = [&](double x1, double y1, double x2, double y2) {
        Shapes::Line line;
        line.Style(line_style);
        line.X1(x1);
        line.Y1(y1);
        line.X2(x2);
        line.Y2(y2);
        children.Append(line);
    };
    auto axis_label = [&](std::wstring_view text, double x, double y, double span, TextAlignment alignment) {
        TextBlock label;
        label.Style(label_style);
        label.Text(hstring(text));
        label.TextAlignment(alignment);
        label.Width(span);
        Canvas::SetLeft(label, x);
        Canvas::SetTop(label, y);
        children.Append(label);
    };

    if (_show_spectrum == false) {
        const int rows = _mono_waveform ? 4 : 8;
        for (int i = 0; i <= rows; ++i) {
            const double y = plot_top + height * i / rows;
            grid_line(plot_left, y, plot_left + width, y);
        }
        if (_mono_waveform) {
            axis_label(L"Mono", 0, plot_top + height * 0.5 - 6, plot_left - 4, TextAlignment::Right);
        } else {
            axis_label(L"L", 0, plot_top + height * 0.25 - 6, plot_left - 7, TextAlignment::Right);
            axis_label(L"R", 0, plot_top + height * 0.75 - 6, plot_left - 7, TextAlignment::Right);
        }
        if (_duration > 0) {
            constexpr double label_width = 56;
            const double begin = _editing ? static_cast<double>(_view.first) / sounddesk::output_rate : 0.;
            const double span = _editing ? static_cast<double>(_view.size()) / sounddesk::output_rate : _duration;
            const double raw_step = std::max(0.001, span / std::max(1., std::floor(width / 84)));
            const double scale = std::pow(10., std::floor(std::log10(raw_step)));
            const double units = raw_step / scale;
            const double step = scale * (units <= 1 ? 1 : units <= 2 ? 2 : units <= 5 ? 5 : 10);
            const double label_y = plot_top + height + 6;
            for (double time = begin; time < (begin + span); time += step) {
                const double x = plot_left + width * (time - begin) / span;
                if ((time > begin) && ((x + label_width) > (plot_left + width))) {
                    break;
                }
                grid_line(x, plot_top, x, plot_top + height);
                axis_label(ruler_text(time, step), x - label_width / 2, label_y, label_width, TextAlignment::Center);
            }
            grid_line(plot_left + width, plot_top, plot_left + width, plot_top + height);
            if (width > label_width) {
                axis_label(ruler_text(begin + span, step), plot_left + width - label_width / 2, label_y,
                    label_width, TextAlignment::Center);
            }
        }
        return;
    }

    for (int decibels = 0; decibels >= -72; decibels -= 18) {
        const double y = plot_top + height * -decibels / 72;
        grid_line(plot_left, y, plot_left + width, y);
        axis_label(std::to_wstring(decibels), 0, y - 6, plot_left - 7, TextAlignment::Right);
    }
    constexpr std::pair<int, std::wstring_view> ticks[]{{20, L"20 Hz"}, {50, L"50"}, {100, L"100"}, {200, L"200"},
        {500, L"500"}, {1000, L"1k"}, {2000, L"2k"}, {5000, L"5k"}, {10000, L"10k"}, {20000, L"20k"}};
    for (const auto& [frequency, label] : ticks) {
        if ((width < 400) && ((frequency == 50) || (frequency == 200) || (frequency == 500) || (frequency == 5000))) {
            continue;
        }
        const double x = plot_left + width * std::log10(frequency / 20.) / 3;
        grid_line(x, plot_top, x, plot_top + height);
        axis_label(label, x - 19, plot_top + height + 6, 38, TextAlignment::Center);
    }
}

void MainWindow::draw_spectrum() {
    const double width = Plot().ActualWidth() - plot_left - plot_right;
    const double height = Plot().ActualHeight() - plot_top - plot_bottom;
    if ((width <= 0) || (height <= 0)) {
        return;
    }
    std::array<Point, sounddesk::spectrum_bands + 2> filled;
    const auto floor = static_cast<float>(plot_top + height);
    filled.front() = {static_cast<float>(plot_left), floor};
    for (size_t i = 0; i < _levels.size(); ++i) {
        filled[i + 1] = {static_cast<float>(plot_left + width * i / (_levels.size() - 1)),
            static_cast<float>(floor - height * _levels[i])};
    }
    filled.back() = {static_cast<float>(plot_left + width), floor};
    SpectrumFill().Points().ReplaceAll(filled);
    SpectrumLine().Points().ReplaceAll({filled.data() + 1, filled.data() + 1 + _levels.size()});
}

void MainWindow::draw_waveform() {
    draw_selection();
    const double width = Plot().ActualWidth() - plot_left - plot_right;
    const double height = Plot().ActualHeight() - plot_top - plot_bottom;
    if ((width <= 0) || (height <= 0)) {
        return;
    }
    const auto& data = _detail ? _detail : _waveform_data;
    const bool has_peaks = (data != nullptr) && (data->peaks.empty() == false) && (_duration > 0);
    const bool show_status = (has_peaks == false) && (_session != 0);
    WaveformStatus().Visibility(show_status ? Visibility::Visible : Visibility::Collapsed);
    set_text(WaveformStatus(), (data != nullptr) && (data->failed || data->complete) ? L"Waveform unavailable" : L"Building waveform…");
    WaveformStatus().Width(width);
    WaveformStatus().TextAlignment(TextAlignment::Center);
    Canvas::SetLeft(WaveformStatus(), plot_left);
    Canvas::SetTop(WaveformStatus(), plot_top + height * 0.5 - 24);

    std::vector<Point> left;
    std::vector<Point> right;
    if (has_peaks) {
        const double timeline_frames = _editing ? static_cast<double>(_view.size()) : _duration * sounddesk::output_rate;
        const double shown_frames = std::min(timeline_frames, static_cast<double>(data->frames));
        const double extent = width * shown_frames / timeline_frames;
        const uint64_t start = (_editing && (_detail == nullptr)) ? _view.first : 0;
        const auto first_peak = start / data->frames_per_peak;
        const auto last_peak = std::min(data->peaks.size(), static_cast<size_t>(std::ceil((start + shown_frames) / data->frames_per_peak)));
        const size_t peaks = last_peak - first_peak;
        const size_t columns = std::min(peaks, static_cast<size_t>(std::clamp(std::ceil(extent), 1., 2048.)));
        const double amplitude = height * (_mono_waveform ? 0.46 : 0.23);
        const auto points = 2 * (columns + 1);
        left.resize(points);
        if (_mono_waveform == false) {
            right.resize(points);
        }
        const double left_center = plot_top + height * (_mono_waveform ? 0.5 : 0.25);
        const double right_center = plot_top + height * 0.75;
        const auto append = [&](size_t column, const sounddesk::WaveformPeak& peak, double raw_x) {
            const auto x = static_cast<float>(raw_x);
            const auto bottom = points - 1 - column;
            left[column] = {x, static_cast<float>(left_center - amplitude * peak.high.left)};
            left[bottom] = {x, static_cast<float>(left_center - amplitude * peak.low.left)};
            if (_mono_waveform == false) {
                right[column] = {x, static_cast<float>(right_center - amplitude * peak.high.right)};
                right[bottom] = {x, static_cast<float>(right_center - amplitude * peak.low.right)};
            }
        };
        for (size_t column = 0; column < columns; ++column) {
            const size_t first = first_peak + column * peaks / columns;
            const size_t end = first_peak + (column + 1) * peaks / columns;
            auto peak = data->peaks[first];
            for (size_t i = first + 1; i < end; ++i) {
                peak.merge(data->peaks[i]);
            }
            const double offset = std::max(0., static_cast<double>(first) * data->frames_per_peak - start);
            append(column, peak, plot_left + width * offset / timeline_frames);
            if (column + 1 == columns) {
                append(columns, peak, plot_left + extent);
            }
        }
    }
    WaveformLeft().Points().ReplaceAll(left);
    WaveformRight().Points().ReplaceAll(right);
}

double MainWindow::plot_fraction(double x) {
    const double width = Plot().ActualWidth() - plot_left - plot_right;
    return std::clamp((x - plot_left) / std::max(1., width), 0., 1.);
}

void MainWindow::move_plot_pointer(double x) {
    if (_selection_anchor) {
        const auto frame = _view.first + static_cast<uint64_t>(std::llround(plot_fraction(x) * _view.size()));
        _selection = {std::min(*_selection_anchor, frame), std::max(*_selection_anchor, frame)};
        draw_selection();
        update_editor();
    } else {
        preview_seek(x);
    }
}

void MainWindow::draw_selection() {
    const double width = Plot().ActualWidth() - plot_left - plot_right;
    const double height = Plot().ActualHeight() - plot_top - plot_bottom;
    const bool visible = _editing && (_selection.size() > 0) && (_view.size() > 0) && (width > 0) && (height > 0) &&
        (_selection.first < _view.end) && (_selection.end > _view.first);
    SelectionArea().Visibility(visible ? Visibility::Visible : Visibility::Collapsed);
    RangeStart().Visibility((visible && (_selection.first >= _view.first)) ? Visibility::Visible : Visibility::Collapsed);
    RangeEnd().Visibility((visible && (_selection.end <= _view.end)) ? Visibility::Visible : Visibility::Collapsed);
    if (visible == false) {
        return;
    }
    const double left = plot_left + width * (std::max(_view.first, _selection.first) - _view.first) / _view.size();
    const double right = plot_left + width * (std::min(_view.end, _selection.end) - _view.first) / _view.size();
    SelectionArea().Width(right - left);
    Canvas::SetLeft(SelectionArea(), left);
    Canvas::SetLeft(RangeStart(), left - 1.5);
    Canvas::SetLeft(RangeEnd(), right - 1.5);
    for (const auto& element : {SelectionArea(), RangeStart(), RangeEnd()}) {
        element.Height(height);
        Canvas::SetTop(element, plot_top);
    }
}

void MainWindow::plot_wheel(const IInspectable&, const Input::PointerRoutedEventArgs& args) {
    if (_editing && (_show_spectrum == false) && (_job == nullptr) && (_plot_pointer.has_value() == false)) {
        const auto point = args.GetCurrentPoint(Plot());
        zoom(point.Properties().MouseWheelDelta() > 0 ? 0.5 : 2., plot_fraction(point.Position().X));
        args.Handled(true);
    }
}

void MainWindow::zoom(double factor, double anchor) {
    const auto frames = _waveform_data->frames;
    const auto size = factor == 0 ? frames : std::clamp(static_cast<uint64_t>(_view.size() * factor),
        std::min<uint64_t>(frames, sounddesk::output_rate / 100), frames);
    const auto first = std::clamp(_view.first + anchor * (static_cast<double>(_view.size()) - size),
        0., static_cast<double>(frames - size));
    _view = {static_cast<uint64_t>(first), static_cast<uint64_t>(first) + size};
    request_detail();
    draw_axes();
    draw_waveform();
    update_playhead(_player.position());
}

void MainWindow::update_playhead(double position) {
    if (_duration > 0) {
        const double width = Plot().ActualWidth() - plot_left - plot_right;
        const auto fraction = _editing ? (position * sounddesk::output_rate - _view.first) / _view.size() : position / _duration;
        const bool visible = (width > 0) && (Plot().ActualHeight() > (plot_top + plot_bottom)) &&
            (fraction >= 0) && (fraction <= 1);
        Playhead().Visibility(visible ? Visibility::Visible : Visibility::Collapsed);
        PlayheadOffset().X(plot_left + width * std::clamp(fraction, 0., 1.));
    }
}

}
