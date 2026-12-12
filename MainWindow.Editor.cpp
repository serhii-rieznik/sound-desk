#include "pch.h"
#include "MainWindow.xaml.h"

#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Windows::Foundation;
using sounddesk::FrameRange;
using sounddesk::output_rate;

namespace winrt::SoundDesk::implementation {

bool MainWindow::confirm_discard() {
    if (_saving) {
        MessageBoxW(_hwnd, L"Wait for the WAV copy to finish or cancel the save first.", L"Sound Desk", MB_OK);
        return false;
    }
    if (_history.empty() || (_history[_revision] == _saved.lock())) {
        return true;
    }
    return MessageBoxW(_hwnd, L"Discard unsaved edits? Your original file will stay unchanged.",
        L"Sound Desk", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

void MainWindow::reset_editor() {
    if (_job) {
        _job->store(true);
        _job.reset();
    }
    if (_zoom_request) {
        _zoom_request->store(true);
        _zoom_request.reset();
    }
    _detail.reset();
    _history.clear();
    _revision = 0;
    _saved.reset();
    _selection = {};
    _selection_anchor.reset();
    _audition = false;
    if (_editing && (_closed == false)) {
        show_editor(false);
    }
}

void MainWindow::show_editor(bool visible) {
    if (_editing == visible) {
        return;
    }
    stop_audition();
    if (visible && _show_spectrum) {
        switch_plot(nullptr, nullptr);
    }
    if (EditBar() == nullptr) {
        FindName(L"RangeTools");
        FindName(L"EditBar");
        const auto parameter_changed = [this](auto&&, auto&&) {
            stop_audition();
            update_effect();
        };
        Peak().ValueChanged(parameter_changed);
        Semitones().ValueChanged(parameter_changed);
        Cents().ValueChanged(parameter_changed);
    }
    _editing = visible;
    EditBar().Visibility(visible ? Visibility::Visible : Visibility::Collapsed);
    EditButton().Content(box_value(visible ? L"Done" : L"Edit"));
    if (visible) {
        _ui_error.clear();
        _view = {0, _waveform_data->frames};
        if (_history.empty()) {
            run_job(Job::prepare, {});
        }
    } else {
        _selection = {};
        _selection_anchor.reset();
        if (_zoom_request) {
            _zoom_request->store(true);
            _zoom_request.reset();
        }
        _detail.reset();
        if (_history.size() == 1) {
            _player.resume_source(_history.front()->waveform()->seek_index);
            _history.clear();
            _waveform.recheck();
        }
        PlotTitle().Text(_show_spectrum ? L"Spectrum" : L"Waveform");
        PlotTitle().ClearValue(FrameworkElement::MaxWidthProperty());
        PlotUnits().Visibility(_show_spectrum ? Visibility::Visible : Visibility::Collapsed);
        Automation::AutomationProperties::SetName(Plot(), _show_spectrum
            ? L"Live frequency spectrum" : L"Waveform timeline. Select a position to seek.");
        RangeTools().Visibility(Visibility::Collapsed);
    }
    draw_axes();
    draw_waveform();
    refresh();
}

FrameRange MainWindow::scope() const {
    return _selection.size() > 0 ? _selection : FrameRange{0, _waveform_data->frames};
}

void MainWindow::update_editor() {
    if (_editing == false) {
        return;
    }
    const bool busy = _job != nullptr;
    const bool ready = (_history.empty() == false) && (busy == false);
    const bool selected = _selection.size() > 0;
    const auto tools = busy ? Visibility::Collapsed : Visibility::Visible;
    RangeTools().Visibility(_show_spectrum ? Visibility::Collapsed : tools);
    EditTools().Visibility(tools);
    JobTools().Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
    JobProgress().IsActive(busy);
    const auto width = Plot().ActualWidth();
    const bool stacked = width < 750;
    PitchTools().RowSpacing(stacked ? 6 : 0);
    Grid::SetColumn(CentsTools(), stacked ? 0 : 1);
    Grid::SetRow(CentsTools(), stacked ? 1 : 0);
    Grid::SetColumnSpan(SemitonesTools(), stacked ? 2 : 1);
    Grid::SetColumnSpan(CentsTools(), stacked ? 2 : 1);
    const bool compact = width < 540;
    PreviewIcon().Visibility(compact ? Visibility::Collapsed : Visibility::Visible);
    PreviewIcon().Glyph(_audition ? L"\uE71A" : L"\uE768");
    PreviewLabel().Text(_audition ? L"Stop" : L"Preview");
    Automation::AutomationProperties::SetName(Preview(), PreviewLabel().Text());
    ApplyEdit().Content(box_value(compact ? L"Apply" : selected ? L"Apply to selection" : L"Apply to track"));
    EditHint().Visibility(width < 670 ? Visibility::Collapsed : Visibility::Visible);
    update_effect();
    PlayRange().IsEnabled(ready && selected);
    ClearRange().IsEnabled(selected);
    Undo().IsEnabled(ready && (_revision > 0));
    Redo().IsEnabled(ready && ((_revision + 1) < _history.size()));
    const auto description = selected
        ? std::format(L"{:.3f} – {:.3f} s", static_cast<double>(_selection.first) / output_rate,
            static_cast<double>(_selection.end) / output_rate)
        : std::wstring(L"Entire track");
    PlotTitle().Text(hstring(description));
    PlotTitle().MaxWidth(std::max(0., width - (_show_spectrum ? 210 : 350)));
    PlotUnits().Visibility(Visibility::Collapsed);
    Automation::AutomationProperties::SetName(Plot(), L"Drag to select audio, click to seek and scroll to zoom.");
}

double MainWindow::effect_value() {
    return Effect().SelectedIndex() == 1 ? Semitones().Value() + Cents().Value() / 100 : Peak().Value();
}

void MainWindow::update_effect() {
    if (_editing == false) {
        return;
    }
    const bool pitch = Effect().SelectedIndex() == 1;
    const double value = effect_value();
    const wchar_t* hint = _selection.size() > 0 ? L"From selection start · up to 8 s" : L"From playhead · up to 8 s";
    const bool valid = std::isfinite(value) && ((pitch == false) || ((value != 0) && (std::abs(value) <= 12)));
    if (_audition) {
        hint = L"Stop to return to the playhead";
    } else if (std::isfinite(value) == false) {
        hint = L"Enter an effect value";
    } else if (valid == false) {
        hint = value == 0 ? L"Choose a pitch shift" : L"Stay within one octave";
    }
    ApplyEdit().IsEnabled(valid);
    Preview().IsEnabled(valid || _audition);
    ResetEffect().IsEnabled(pitch ? ((Semitones().Value() != 0) || (Cents().Value() != 0)) : (value != -1));
    EditHint().Text(hint);
}

void MainWindow::effect_changed(const IInspectable&, const SelectionChangedEventArgs&) {
    if (PeakTools() && PitchTools()) {
        const bool pitch = Effect().SelectedIndex() == 1;
        PeakTools().Visibility(pitch ? Visibility::Collapsed : Visibility::Visible);
        PitchTools().Visibility(pitch ? Visibility::Visible : Visibility::Collapsed);
        stop_audition();
        update_effect();
    }
}

void MainWindow::display_revision(double position, bool playing) {
    _seek_timer.Stop();
    _seek_pending = false;
    const auto& current = _history[_revision];
    _player.listen(current, current->whole(), position, playing);
    refresh();
}

void MainWindow::stop_audition() {
    if (_audition) {
        _audition = false;
        display_revision(_return_position, _resume);
    }
}

void MainWindow::save_copy() {
    try {
        const auto dialog = create_instance<IFileSaveDialog>(CLSID_FileSaveDialog);
        check_hresult(dialog->SetTitle(L"Save a new copy · 48 kHz stereo · 32-bit float"));
        check_hresult(dialog->SetOptions(FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_STRICTFILETYPES));
        const COMDLG_FILTERSPEC types[]{{L"WAV audio", L"*.wav"}};
        check_hresult(dialog->SetFileTypes(1, types));
        check_hresult(dialog->SetDefaultExtension(L"wav"));
        const auto name = std::filesystem::path(_player.file_path()).stem().wstring() + L" - edited.wav";
        check_hresult(dialog->SetFileName(name.c_str()));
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
        run_job(Job::save, path);
    } catch (const hresult_error& error) {
        _ui_error = error.message().c_str();
        refresh();
    }
}

void MainWindow::edit_click(const IInspectable& sender, const RoutedEventArgs&) {
    if (sender == EditButton()) {
        if (EditButton().IsEnabled()) {
            show_editor(_editing == false);
        }
        return;
    }
    if (_job) {
        if (sender == CancelEdit()) {
            _job->store(true);
            JobStatus().Text(L"Canceling…");
        }
        return;
    }
    if (_history.empty()) {
        return;
    }
    _ui_error.clear();
    if ((sender == ZoomIn()) || (sender == ZoomOut()) || (sender == Fit())) {
        const double center = _selection.size() > 0 ? _selection.first + _selection.size() * 0.5 : _player.position() * output_rate;
        const double anchor = std::clamp((center - _view.first) / _view.size(), 0., 1.);
        zoom(sender == Fit() ? 0. : sender == ZoomIn() ? 0.5 : 2., anchor);
        return;
    }
    if ((sender == Preview()) && _audition) {
        stop_audition();
        return;
    }
    if ((sender == Undo()) || (sender == Redo())) {
        if ((sender == Undo()) && (_revision > 0)) {
            --_revision;
        } else if ((sender == Redo()) && ((_revision + 1) < _history.size())) {
            ++_revision;
        } else {
            return;
        }
        const auto position = _audition ? _return_position : _player.position();
        const bool playing = _audition ? _resume : _player.snapshot().wants_playback;
        _audition = false;
        display_revision(position, playing);
        request_detail();
        return;
    }
    stop_audition();
    if (sender == ResetEffect()) {
        if (Effect().SelectedIndex() == 1) {
            Semitones().Value(0);
            Cents().Value(0);
        } else {
            Peak().Value(-1);
        }
    } else if (sender == ClearRange()) {
        _selection = {};
        draw_selection();
        update_editor();
    } else if (sender == PlayRange()) {
        const auto status = _player.snapshot();
        _return_position = status.position;
        _resume = status.wants_playback;
        _audition = true;
        _player.listen(_history[_revision], scope(), 0, true);
        refresh();
    } else if (sender == SaveCopy()) {
        save_copy();
    } else if ((sender == ApplyEdit()) || (sender == Preview())) {
        run_job(sender == Preview() ? Job::preview : Job::apply, {});
    }
}

void MainWindow::edit_shortcut(const Input::KeyboardAccelerator& accelerator,
    const Input::KeyboardAcceleratorInvokedEventArgs& args) {
    using Windows::System::VirtualKey;
    const auto key = accelerator.Key();
    if (((key == VirtualKey::A) || (key == VirtualKey::Z) || (key == VirtualKey::Y)) &&
        Input::FocusManager::GetFocusedElement(Root().XamlRoot()).try_as<TextBox>()) {
        return;
    }
    if (key == VirtualKey::E) {
        edit_click(EditButton(), nullptr);
    } else if (key == VirtualKey::Escape) {
        if (_editing == false) {
            return;
        }
        if (_job) {
            edit_click(CancelEdit(), nullptr);
        } else if (_audition) {
            stop_audition();
        } else if (_selection.size() > 0) {
            edit_click(ClearRange(), nullptr);
        } else {
            show_editor(false);
        }
    } else if ((key == VirtualKey::A) && EditButton().IsEnabled()) {
        show_editor(true);
        stop_audition();
        _selection = {0, _waveform_data->frames};
        draw_selection();
        update_editor();
    } else if ((_history.empty() == false) && (_job == nullptr)) {
        if (key == VirtualKey::S) {
            show_editor(true);
            edit_click(SaveCopy(), nullptr);
        } else if ((key == VirtualKey::Z) || (key == VirtualKey::Y)) {
            edit_click(key == VirtualKey::Z ? Undo() : Redo(), nullptr);
        }
    } else {
        return;
    }
    args.Handled(true);
}

fire_and_forget MainWindow::run_job(Job job, std::wstring destination) {
    const auto waveform = _waveform_data;
    const auto path = _player.file_path();
    const auto original = _history.empty() ? nullptr : _history[_revision];
    const auto range = scope();
    const bool pitch = Effect().SelectedIndex() == 1;
    const double value = effect_value();
    if (((job == Job::preview) || (job == Job::apply)) && (std::isfinite(value) == false)) {
        _ui_error = L"Enter an effect value.";
        refresh();
        co_return;
    }
    std::optional<FrameRange> preview;
    if (job == Job::preview) {
        if (_seek_pending) {
            commit_seek(_seek_position);
        }
        _return_position = _player.position();
        preview = original->preview_range(_selection, _return_position);
        if (preview->size() == 0) {
            _ui_error = L"Move the playhead before the end to preview.";
            refresh();
            co_return;
        }
    }
    const auto session = _session;
    _ui_error.clear();
    const auto canceled = _job = std::make_shared<std::atomic_bool>(false);
    _saving = job == Job::save;
    JobStatus().Text(job == Job::prepare ? L"Preparing audio…" : job == Job::save ? L"Saving copy…" :
        pitch ? L"Shifting pitch…" : L"Normalizing…");
    refresh();
    const auto weak = get_weak();
    const auto queue = DispatcherQueue();
    co_await resume_background();
    sounddesk::RevisionPtr result;
    std::wstring error;
    try {
        if (job == Job::prepare) {
            result = sounddesk::Revision::open(path, waveform, *canceled);
        } else if (job == Job::save) {
            original->save(destination, *canceled);
        } else if (pitch) {
            result = original->pitch(range, value, preview, *canceled);
        } else {
            result = original->normalize(range, value, *canceled);
        }
    } catch (const std::exception& failure) {
        error = to_hstring(failure.what()).c_str();
    }
    queue.TryEnqueue([weak, job, preview, session, canceled, result = std::move(result), error = std::move(error)] {
        const auto window = weak.get();
        if ((window == nullptr) || window->_closed || (window->_job != canceled)) {
            return;
        }
        window->_job.reset();
        window->_saving = false;
        window->JobStatus().Text(L"");
        if ((error.empty() == false) || (canceled->load() && (job != Job::save))) {
            if (canceled->load() == false) {
                window->_ui_error = error;
            }
            if (job == Job::prepare) {
                window->show_editor(false);
            }
            window->refresh();
            return;
        }
        const auto status = window->_player.snapshot();
        auto& history = window->_history;
        if (job == Job::save) {
            window->_saved = history[window->_revision];
            window->_ui_error = L"Saved WAV copy";
        } else if (job == Job::prepare) {
            history.push_back(result);
            window->_saved = result;
        } else if (preview) {
            // A seek during processing takes precedence over the earlier preview request.
            if ((status.session_id == session) && (window->_seek_pending == false)) {
                window->_audition = true;
                window->_resume = status.wants_playback;
                window->_player.listen(result, *preview, static_cast<double>(preview->first) / output_rate, true);
            }
        } else {
            history.resize(window->_revision + 1);
            history.push_back(result);
            ++window->_revision;
            window->display_revision(status.position, status.wants_playback);
            window->request_detail();
        }
        window->refresh();
    });
}

fire_and_forget MainWindow::request_detail() {
    if (_zoom_request) {
        _zoom_request->store(true);
    }
    _detail.reset();
    const auto view = _view;
    if ((_editing == false) || _history.empty() || (view == _history[_revision]->whole())) {
        co_return;
    }
    const auto revision = _history[_revision];
    const auto weak = get_weak();
    const auto queue = DispatcherQueue();
    const auto canceled = _zoom_request = std::make_shared<std::atomic_bool>(false);
    co_await resume_background();
    try {
        auto data = revision->detail(view, *canceled);
        queue.TryEnqueue([weak, canceled, data = std::move(data)] {
            if (auto window = weak.get(); window && (window->_zoom_request == canceled) && (canceled->load() == false)) {
                window->_detail = data;
                window->draw_waveform();
            }
        });
    } catch (const std::exception&) {
        // The overview remains visible while a newer zoom request supersedes this one.
    }
}

}
