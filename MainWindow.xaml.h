#pragma once

#include "MainWindow.g.h"
#include "Player.h"
#include "Spectrum.h"
#include "Waveform.h"

#include <optional>

namespace winrt::SoundDesk::implementation {

// Audio and file activations can arrive before WinUI has a dispatcher.
struct Startup {
    void open(std::wstring path);
    void redirect(std::wstring path);
    void notify();

    std::mutex mutex;
    std::wstring pending;
    std::function<void(std::wstring)> activate;
    std::function<void()> changed;
    std::wstring error;
    sounddesk::Player player{[this] { notify(); }};
    sounddesk::WaveformLoader waveform{[this] { notify(); }};
};

struct MainWindow : MainWindowT<MainWindow> {
    MainWindow();
    explicit MainWindow(std::shared_ptr<Startup> startup);
    void attach(const Microsoft::UI::Xaml::Window& window);

    void open_click(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::RoutedEventArgs&);
    fire_and_forget file_action(const Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs&);
    void open_shortcut(const Microsoft::UI::Xaml::Input::KeyboardAccelerator&,
        const Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs& args);
    void play_click(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::RoutedEventArgs&);
    void loop_changed(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::RoutedEventArgs&);
    void mute_click(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::RoutedEventArgs&);
    void volume_changed(const Windows::Foundation::IInspectable&,
        const Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs& args);
    void seek_changed(const Windows::Foundation::IInspectable&,
        const Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs& args);
    void drag_over(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::DragEventArgs& args);
    fire_and_forget drop_file(const Windows::Foundation::IInspectable&, Microsoft::UI::Xaml::DragEventArgs args);
    void resize_plot(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::SizeChangedEventArgs&);
    void switch_plot(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::RoutedEventArgs&);
    void plot_pressed(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& args);
    void plot_moved(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& args);
    void plot_released(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& args);
    void plot_capture_lost(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& args);
    void plot_wheel(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& args);
    void edit_click(const Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs&);
    void edit_shortcut(const Microsoft::UI::Xaml::Input::KeyboardAccelerator& accelerator,
        const Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs& args);
    void effect_changed(const Windows::Foundation::IInspectable&, const Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs&);

private:
    void open_file(std::wstring path);
    void choose_file();
    void toggle_playback();
    std::function<void()> refresh_callback();
    void update_visibility();
    void refresh();
    void animate();
    void update_spectrum(bool playing);
    void update_timeline(double position);
    void draw_axes();
    void draw_spectrum();
    void draw_waveform();
    void update_playhead(double position);
    void commit_seek(double position);
    void preview_seek(double x);
    void update_colors();
    void update_icons();
    enum class Job { prepare, preview, apply, save };
    bool confirm_discard();
    void reset_editor();
    void show_editor(bool visible);
    void update_editor();
    double effect_value();
    void update_effect();
    void stop_audition();
    void display_revision(double position, bool playing);
    void save_copy();
    fire_and_forget run_job(Job job, std::wstring destination);
    sounddesk::FrameRange scope() const;
    double plot_fraction(double x);
    void move_plot_pointer(double x);
    void draw_selection();
    void zoom(double factor, double anchor);
    fire_and_forget request_detail();

    std::shared_ptr<Startup> _startup;
    sounddesk::Player& _player;
    sounddesk::WaveformLoader& _waveform;
    std::shared_ptr<const sounddesk::WaveformData> _waveform_data;
    sounddesk::SpectrumAnalyzer _analyzer;
    sounddesk::SpectrumFrame _frame;
    sounddesk::SpectrumBands _levels{};
    Microsoft::UI::Dispatching::DispatcherQueueTimer _timer{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueueTimer _seek_timer{nullptr};
    Microsoft::UI::Xaml::XamlRoot::Changed_revoker _waveform_scale_changed;
    Microsoft::UI::Windowing::AppWindow _app_window{nullptr};
    winrt::event_token _window_changed{};
    HWND _hwnd = nullptr;
    using Icon = std::unique_ptr<std::remove_pointer_t<HICON>, decltype(&DestroyIcon)>;
    Icon _small_icon{nullptr, DestroyIcon};
    Icon _large_icon{nullptr, DestroyIcon};
    UINT _icon_dpi = 0;
    uint64_t _session = 0;
    uint64_t _file_request = 0;
    int64_t _elapsed_second = 0;
    std::optional<uint32_t> _plot_pointer;
    bool _visible = false;
    bool _closed = false;
    bool _show_spectrum = false;
    bool _mono_waveform = false;
    bool _updating_seek = false;
    bool _seek_pending = false;
    double _seek_position = 0;
    double _duration = 0;
    double _mute_restore = 80;
    std::wstring& _ui_error;
    std::vector<sounddesk::RevisionPtr> _history;
    size_t _revision = 0;
    std::weak_ptr<const sounddesk::Revision> _saved;
    std::shared_ptr<std::atomic_bool> _job;
    std::shared_ptr<std::atomic_bool> _zoom_request;
    std::shared_ptr<const sounddesk::WaveformData> _detail;
    sounddesk::FrameRange _view;
    sounddesk::FrameRange _selection;
    std::optional<uint64_t> _selection_anchor;
    bool _editing = false;
    bool _saving = false;
    bool _audition = false;
    bool _resume = false;
    double _return_position = 0;
};

}

namespace winrt::SoundDesk::factory_implementation {

struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};

}
