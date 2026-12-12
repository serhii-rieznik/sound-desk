#include "Player.h"
#include "Decoder.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <system_error>
#include <type_traits>

namespace sounddesk {
namespace {

using Microsoft::WRL::ComPtr;

class Event {
public:
    explicit Event(bool manual_reset) : _handle(CreateEventW(nullptr, manual_reset, FALSE, nullptr)) {
        if (_handle == nullptr) {
            throw std::system_error(GetLastError(), std::system_category(), "Could not create an audio event");
        }
    }
    ~Event() { CloseHandle(_handle); }
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;

    HANDLE get() const { return _handle; }
    void signal() const { SetEvent(_handle); }

private:
    HANDLE _handle;
};

class PcmRing {
public:
    static constexpr size_t capacity = 32768;

    uint64_t written() const { return _written.load(std::memory_order_acquire); }

    size_t append(std::span<const StereoFrame> samples) {
        const auto cursor = _written.load(std::memory_order_relaxed);
        const auto retained = _retained.load(std::memory_order_acquire);
        const size_t count = std::min(samples.size(), capacity - static_cast<size_t>(cursor - retained));
        const size_t offset = cursor % capacity;
        const size_t first = std::min(count, capacity - offset);
        std::copy_n(samples.data(), first, _samples.data() + offset);
        std::copy_n(samples.data() + first, count - first, _samples.data());
        _written.store(cursor + count, std::memory_order_release);
        return count;
    }

    void read(uint64_t cursor, std::span<StereoFrame> samples) const {
        const size_t offset = cursor % capacity;
        const size_t first = std::min(samples.size(), capacity - offset);
        std::copy_n(_samples.data() + offset, first, samples.data());
        std::copy_n(_samples.data(), samples.size() - first, samples.data() + first);
    }

    // A whole short clip is still in the ring at EOF. Tile it into free space without reopening the file.
    void repeat(size_t frames) {
        const auto cursor = _written.load(std::memory_order_relaxed);
        const auto end = _retained.load(std::memory_order_acquire) + capacity;
        for (auto i = cursor; i < end; ++i) {
            _samples[i % capacity] = _samples[(i - frames) % capacity];
        }
        _written.store(end, std::memory_order_release);
    }

    bool retain_history(uint64_t cursor) {
        const auto retained = cursor > fft_size ? cursor - fft_size : 0;
        return _retained.exchange(retained, std::memory_order_release) != retained;
    }

private:
    std::array<StereoFrame, capacity> _samples;
    std::atomic<uint64_t> _written{0};
    std::atomic<uint64_t> _retained{0};
};

class OutputNotifications final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IMMNotificationClient> {
public:
    const Event& changed() const { return _changed; }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if ((flow == eRender) && (role == eMultimedia)) {
            _changed.signal();
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    Event _changed{false};
};

struct AudioError {
    HRESULT result;
    const wchar_t* message;
};

void check(HRESULT result, const wchar_t* message) {
    if (FAILED(result)) {
        throw AudioError{result, message};
    }
}

std::wstring message(const std::exception& error) {
    const char* text = error.what();
    const int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (size <= 1) {
        return L"Playback failed";
    }
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), size);
    result.pop_back();
    return result;
}

struct AudioStream {
    Event buffer_ready{false};
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> output;
    UINT32 capacity = 0;

    explicit AudioStream(IMMDevice& device) {
        check(device.Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(client.GetAddressOf())), L"Could not open the Windows audio output");

        const WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 2, output_rate,
            output_rate * sizeof(StereoFrame), sizeof(StereoFrame), 32, 0};
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY | AUDCLNT_STREAMFLAGS_NOPERSIST;
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 400000, 0, &format, nullptr),
            L"Could not configure the Windows audio output");
        check(client->SetEventHandle(buffer_ready.get()), L"Could not register the audio buffer event");
        check(client->GetBufferSize(&capacity), L"Could not read the audio buffer size");
        check(client->GetService(IID_PPV_ARGS(output.GetAddressOf())), L"Could not access the audio render buffer");
    }

    bool stop_and_reset() const {
        return (SUCCEEDED(client->Stop())) && (SUCCEEDED(client->Reset()));
    }
};

bool needs_new_output(HRESULT result) {
    return (result == AUDCLNT_E_DEVICE_INVALIDATED) || (result == AUDCLNT_E_RESOURCES_INVALIDATED) ||
        (result == AUDCLNT_E_SERVICE_NOT_RUNNING);
}

}

struct Player::Session {
    Session(uint64_t id, std::wstring path, double origin, bool playing, MediaInfo info,
        const std::atomic<float>& gain, const std::atomic_bool& visualize, const std::atomic_bool& loop,
        const std::function<void()>& on_changed, std::shared_ptr<const Mp3SeekIndex> seek_index,
        RevisionPtr audio, FrameRange range)
        : id(id), path(std::move(path)), origin(origin), playing(playing), gain(gain), visualization(visualize),
          loop(loop), on_changed(on_changed), seek_index(std::move(seek_index)), audio(std::move(audio)), range(range),
          info(std::move(info)), playhead(origin) {}

    void cancel() {
        canceled.store(true, std::memory_order_relaxed);
        stop.signal();
    }

    void fail(std::wstring text) {
        {
            std::lock_guard lock(details);
            error = std::move(text);
        }
        set_state(PlaybackState::error);
        cancel();
    }

    void set_state(PlaybackState next) {
        if ((state.load(std::memory_order_relaxed) != next) &&
            (state.exchange(next, std::memory_order_acq_rel) != next) && on_changed) {
            on_changed();
        }
    }

    void update_position(uint64_t position, bool wants_playback) {
        played = position;
        playhead.store(pass_origin + static_cast<double>(position - pass_start) / output_rate, std::memory_order_relaxed);
        if (ring.retain_history(position)) {
            available.signal();
        }
        if ((visualization.load(std::memory_order_relaxed) == false) ||
            ((analysis.session_id != 0) && ((position == analysis.sample_position) ||
                (wants_playback && ((position - analysis.sample_position) < static_cast<uint64_t>(output_rate / 30)))))) {
            return;
        }
        // A paused seek has no played history yet. Inspect the samples queued at the new playhead.
        const uint64_t window_end = ((position == 0) && (wants_playback == false))
            ? std::min<uint64_t>(ring.written(), fft_size) : position;
        if ((window_end == 0) || ((position == 0) && (window_end < fft_size) && (boundary.load() == no_boundary))) {
            return;
        }
        std::unique_lock lock(analysis_mutex, std::try_to_lock);
        if (lock.owns_lock() == false) {
            return;
        }
        const size_t span = static_cast<size_t>(std::min<uint64_t>(window_end, fft_size));
        auto samples = std::span(analysis.pcm);
        std::fill(samples.begin(), samples.end() - span, StereoFrame{});
        ring.read(window_end - span, samples.last(span));
        analysis.sample_position = position;
        analysis.session_id = id;
        lock.unlock();
        if ((wants_playback == false) && on_changed) {
            on_changed();
        }
    }

    // Return false when the default output changes and this stream must be replaced.
    bool render_to(AudioStream& stream, const Event& output_changed) {
        const auto& [buffer_ready, client, output, capacity] = stream;
        uint64_t submitted = played;
        bool running = false;
        bool starved = false;
        const HANDLE events[]{stop.get(), output_changed.get(), buffer_ready.get(), changed.get(), data_ready.get()};
        while (canceled.load(std::memory_order_relaxed) == false) {
            const bool wants_playback = playing.load(std::memory_order_relaxed);
            if ((wants_playback == false) && running) {
                check(client->Stop(), L"Could not pause Windows audio playback");
                running = false;
            }
            UINT32 padding = 0;
            check(client->GetCurrentPadding(&padding), L"Could not read the audio position");
            const auto heard = std::max(played, submitted - padding);
            const auto written = ring.written();
            const auto end = boundary.load(std::memory_order_acquire);
            const bool repeat = loop.load(std::memory_order_relaxed);
            if (heard >= end) {
                if ((repeat == false) || (wants_playback == false) || empty_pass) {
                    update_position(end, false);
                    playing.store(false, std::memory_order_relaxed);
                    set_state(PlaybackState::ended);
                    cancel();
                    return true;
                }
                // Keep the output clock and spectrum continuous. Only the displayed file position wraps.
                pass_origin = static_cast<double>(range.first) / output_rate;
                if (short_clip_frames != 0) {
                    pass_start = heard - (heard - end) % short_clip_frames;
                    boundary.store(pass_start + short_clip_frames, std::memory_order_release);
                } else {
                    pass_start = end;
                    boundary.store(no_boundary, std::memory_order_release);
                    available.signal();
                }
            }
            update_position(heard, wants_playback);
            if (wants_playback) {
                const auto limit = repeat ? written : std::min(written, end);
                const auto ready = limit > submitted ? limit - submitted : 0;
                const auto count = static_cast<UINT32>(std::min<uint64_t>(capacity - padding, ready));
                if (count > 0) {
                    BYTE* buffer = nullptr;
                    check(output->GetBuffer(count, &buffer), L"Could not acquire the audio render buffer");
                    std::span samples(reinterpret_cast<StereoFrame*>(buffer), count);
                    ring.read(submitted, samples);
                    const float volume = gain.load(std::memory_order_relaxed);
                    for (auto& sample : samples) {
                        sample.left *= volume;
                        sample.right *= volume;
                    }
                    check(output->ReleaseBuffer(count, 0), L"Could not submit audio to Windows");
                    submitted += count;
                }
                if ((running == false) && ((padding > 0) || (count > 0))) {
                    check(client->Start(), L"Could not start Windows audio playback");
                    running = true;
                }
                const bool has_audio = (padding > 0) || (count > 0);
                if (running && (has_audio == false) && (starved == false)) {
                    underruns.fetch_add(1, std::memory_order_relaxed);
                }
                starved = has_audio == false;
                set_state(has_audio ? PlaybackState::playing : PlaybackState::buffering);
            } else {
                set_state(PlaybackState::paused);
            }
            // Once started, WASAPI drives rendering. Decoder writes only wake a stopped stream.
            const DWORD event_count = static_cast<DWORD>(std::size(events)) - (running ? 1 : 0);
            const DWORD reason = WaitForMultipleObjects(event_count, events, FALSE, INFINITE);
            if (reason == (WAIT_OBJECT_0 + 1)) {
                return false;
            }
            if (reason == WAIT_OBJECT_0) {
                return true;
            }
            if (reason == WAIT_FAILED) {
                check(HRESULT_FROM_WIN32(GetLastError()), L"Could not wait for the audio output");
            }
        }
        return true;
    }

    void render(IMMDeviceEnumerator& devices, const Event& output_changed, std::optional<AudioStream>& stream) {
        while (canceled.load(std::memory_order_relaxed) == false) {
            try {
                if (WaitForSingleObject(output_changed.get(), 0) == WAIT_OBJECT_0) {
                    stream.reset();
                }
                if (stream.has_value() == false) {
                    ComPtr<IMMDevice> device;
                    const HRESULT result = devices.GetDefaultAudioEndpoint(eRender, eMultimedia, device.GetAddressOf());
                    if (result == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
                        set_state(PlaybackState::waiting_for_output);
                        const HANDLE events[]{stop.get(), output_changed.get()};
                        WaitForMultipleObjects(static_cast<DWORD>(std::size(events)), events, FALSE, INFINITE);
                        continue;
                    }
                    check(result, L"Could not select the default Windows audio output");
                    stream.emplace(*device.Get());
                }
                if (render_to(*stream, output_changed) == false) {
                    stream.reset();
                }
            } catch (const AudioError& error) {
                if (needs_new_output(error.result) == false) {
                    throw;
                }
                stream.reset();
                set_state(PlaybackState::waiting_for_output);
                const HANDLE events[]{stop.get(), output_changed.get()};
                WaitForMultipleObjects(static_cast<DWORD>(std::size(events)), events, FALSE, 500);
            }
        }
    }

    bool wait_for_space() const {
        const HANDLE events[]{stop.get(), available.get()};
        return WaitForMultipleObjects(static_cast<DWORD>(std::size(events)), events, FALSE, INFINITE) == (WAIT_OBJECT_0 + 1);
    }

    struct EditedReader {
        const Revision& audio;
        FrameRange range;
        uint64_t cursor;
        std::array<StereoFrame, 4096> buffer;

        std::span<const StereoFrame> read() {
            const auto samples = std::span(buffer).first(std::min(buffer.size(), range.end - cursor));
            audio.read(cursor, samples);
            cursor += samples.size();
            return samples;
        }

        void rewind() { cursor = range.first; }
    };

    template<typename Reader>
    bool buffer_pass(Reader& decoder) {
        while (canceled.load(std::memory_order_relaxed) == false) {
            auto samples = decoder.read();
            if (samples.empty()) {
                return canceled.load(std::memory_order_relaxed) == false;
            }
            while (samples.empty() == false) {
                const size_t written = ring.append(samples);
                if (written == 0) {
                    if (wait_for_space() == false) {
                        return false;
                    }
                    continue;
                }
                data_ready.signal();
                samples = samples.subspan(written);
            }
        }
        return false;
    }

    template<typename Reader>
    void play_from(std::optional<Reader> decoder, Player& player) {
        if (canceled.load(std::memory_order_relaxed)) {
            return;
        }
        if constexpr (std::is_same_v<Reader, Decoder>) {
            std::lock_guard lock(details);
            info = decoder->info();
        }
        if (on_changed) {
            on_changed();
        }
        player.start_output(*this);
        uint64_t start = 0;
        bool full_pass = origin == (static_cast<double>(range.first) / output_rate);
        while (buffer_pass(*decoder)) {
            const auto end = ring.written();
            const auto frames = end - start;
            // A seek near EOF can leave two boundaries in one buffer. Publish them in order.
            while (boundary.load(std::memory_order_acquire) != no_boundary) {
                if (wait_for_space() == false) {
                    return;
                }
            }
            empty_pass = full_pass && (frames == 0);
            short_clip_frames = (full_pass && (frames <= PcmRing::capacity)) ? frames : 0;
            boundary.store(end, std::memory_order_release);
            data_ready.signal();
            if (empty_pass) {
                return;
            }
            if (short_clip_frames != 0) {
                decoder.reset();
            }
            while (loop.load(std::memory_order_relaxed) == false) {
                if (wait_for_space() == false) {
                    return;
                }
            }
            if (short_clip_frames != 0) {
                do {
                    ring.repeat(short_clip_frames);
                    data_ready.signal();
                } while (wait_for_space());
                return;
            }
            start = end;
            full_pass = true;
            decoder->rewind();
        }
    }

    void play(Player& player) {
        try {
            if (audio != nullptr) {
                const auto frame = static_cast<uint64_t>(std::llround(origin * output_rate));
                play_from(std::optional<EditedReader>(std::in_place, *audio, range, frame), player);
            } else {
                play_from(std::optional<Decoder>(std::in_place, path, canceled, origin, seek_index.get()), player);
            }
        } catch (const std::exception& failure) {
            if (canceled.load(std::memory_order_relaxed) == false) {
                fail(message(failure));
            }
        }
    }

    PlaybackSnapshot snapshot() const {
        std::lock_guard lock(details);
        const auto current_state = error.empty() ? state.load(std::memory_order_acquire) : PlaybackState::error;
        return {id, info, current_state, error, position(), playing.load(std::memory_order_relaxed),
            underruns.load(std::memory_order_relaxed)};
    }

    double position() const { return playhead.load(std::memory_order_relaxed); }

    const uint64_t id;
    const std::wstring path;
    const double origin;
    std::atomic_bool playing;
    const std::atomic<float>& gain;
    const std::atomic_bool& visualization;
    const std::atomic_bool& loop;
    const std::function<void()>& on_changed;
    const std::shared_ptr<const Mp3SeekIndex> seek_index;
    const RevisionPtr audio;
    const FrameRange range;
    mutable std::mutex details;
    MediaInfo info;
    std::wstring error;
    std::atomic<PlaybackState> state{PlaybackState::opening};
    uint64_t played = 0;
    std::atomic<double> playhead;
    uint64_t pass_start = 0;
    double pass_origin = origin;
    static constexpr uint64_t no_boundary = std::numeric_limits<uint64_t>::max();
    std::atomic<uint64_t> boundary{no_boundary};
    uint64_t short_clip_frames = 0;
    bool empty_pass = false;
    std::atomic<uint64_t> underruns{0};
    std::atomic_bool canceled{false};
    Event stop{true};
    Event available{false};
    Event changed{false};
    Event data_ready{false};
    PcmRing ring;
    mutable std::mutex analysis_mutex;
    SpectrumFrame analysis;
};

Player::Player() : Player(std::function<void()>{}) {}

Player::Player(std::function<void()> changed)
    : _on_changed(std::move(changed)), _worker([this](std::stop_token stop) { run(stop); }) {}

Player::~Player() {
    _worker.request_stop();
    if (const auto session = current()) {
        session->cancel();
        CancelSynchronousIo(_worker.native_handle());
    }
}

std::shared_ptr<Player::Session> Player::current() const {
    std::lock_guard lock(_mutex);
    return _session;
}

void Player::replace(std::wstring path, double position, bool playing, MediaInfo info,
    std::shared_ptr<const Mp3SeekIndex> index, RevisionPtr audio, FrameRange range) {
    {
        std::lock_guard lock(_mutex);
        auto next = std::make_shared<Session>(++_serial, std::move(path), position, playing, std::move(info),
            _gain, _visualize, _loop, _on_changed, std::move(index), std::move(audio), range);
        if (_session != nullptr) {
            _session->cancel();
            CancelSynchronousIo(_worker.native_handle());
        }
        _pending_output.reset();
        _session = std::move(next);
    }
    _requests.notify_all();
    if (_on_changed) {
        _on_changed();
    }
}

void Player::open(std::wstring path) {
    replace(std::move(path), 0, true, {}, {}, {}, {});
}

void Player::listen(RevisionPtr audio, FrameRange range, double position, bool playing) {
    if (const auto session = current()) {
        const auto start = static_cast<double>(range.first) / output_rate;
        const auto end = static_cast<double>(range.end) / output_rate;
        replace(session->path, std::clamp(position, start, end), playing, session->snapshot().media,
            {}, std::move(audio), range);
    }
}

void Player::resume_source(std::shared_ptr<const Mp3SeekIndex> index) {
    if (const auto session = current(); session && session->audio) {
        const auto status = session->snapshot();
        replace(session->path, status.position, status.wants_playback, status.media, std::move(index), {}, {});
    }
}

void Player::toggle() {
    const auto session = current();
    if (session == nullptr) {
        return;
    }
    const auto state = session->snapshot().state;
    if ((state == PlaybackState::ended) || (state == PlaybackState::error)) {
        if (session->audio != nullptr) {
            listen(session->audio, session->range, 0, true);
        } else {
            open(session->path);
        }
        return;
    }
    session->playing.store(session->playing.load(std::memory_order_relaxed) == false, std::memory_order_relaxed);
    session->changed.signal();
    if (_on_changed) {
        _on_changed();
    }
}

void Player::seek(double seconds) {
    seek(seconds, {});
}

void Player::loop(bool enabled) {
    _loop.store(enabled, std::memory_order_relaxed);
    if (const auto session = current()) {
        session->available.signal();
        session->changed.signal();
    }
}

void Player::seek(double seconds, std::shared_ptr<const Mp3SeekIndex> index) {
    if (const auto session = current()) {
        const auto status = session->snapshot();
        if ((status.media.codec.empty() == false) && std::isfinite(seconds)) {
            const double position = std::max(0., seconds);
            if (session->audio != nullptr) {
                listen(session->audio, session->audio->whole(), position, status.wants_playback);
            } else {
                replace(session->path, position, status.wants_playback, status.media, std::move(index), {}, {});
            }
        }
    }
}

void Player::volume(float gain) {
    _gain.store(std::clamp(gain, 0.f, 1.f), std::memory_order_relaxed);
}

void Player::visualize(bool visible) {
    const bool was_visible = _visualize.exchange(visible, std::memory_order_relaxed);
    if (visible && (was_visible == false)) {
        if (const auto session = current()) {
            session->changed.signal();
        }
    }
}

std::wstring Player::file_path() const {
    const auto session = current();
    return session != nullptr ? session->path : std::wstring{};
}

PlaybackSnapshot Player::snapshot() const {
    const auto session = current();
    return session != nullptr ? session->snapshot() : PlaybackSnapshot{};
}

double Player::position() const {
    const auto session = current();
    return session != nullptr ? session->position() : 0.;
}

bool Player::spectrum(SpectrumFrame& frame) const {
    const auto session = current();
    if (session == nullptr) {
        return false;
    }
    std::lock_guard lock(session->analysis_mutex);
    const auto& analysis = session->analysis;
    if ((analysis.session_id == 0) || ((frame.session_id == analysis.session_id) &&
        (frame.sample_position == analysis.sample_position))) {
        return false;
    }
    frame = analysis;
    return true;
}

void Player::start_output(Session& session) {
    {
        std::lock_guard lock(_mutex);
        if (_session.get() != &session) {
            return;
        }
        if (_renderer.joinable() == false) {
            _renderer = std::jthread([this](std::stop_token stop) { render(stop); });
        }
        _pending_output = _session;
    }
    _requests.notify_all();
}

void Player::render(std::stop_token stop) {
    std::shared_ptr<Session> session;
    const auto next = [&](bool reuse) {
        std::unique_lock lock(_mutex);
        const auto ready = [&] { return _pending_output != nullptr; };
        if (reuse) {
            // Release the endpoint on EOF, failure or a slow file open. A seek normally takes a few ms.
            if ((_session == session) || (_requests.wait_for(lock, stop, std::chrono::milliseconds(100), ready) == false)) {
                return false;
            }
        } else if (_requests.wait(lock, stop, ready) == false) {
            return false;
        }
        auto pending = std::move(_pending_output);
        lock.unlock();
        session = std::move(pending);
        return true;
    };

    while (next(false)) {
        try {
            check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), L"Could not initialize Windows audio");
            struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
            DWORD task = 0;
            const HANDLE scheduling = AvSetMmThreadCharacteristicsW(L"Audio", &task);
            struct RevertScheduling {
                HANDLE handle;
                ~RevertScheduling() { if (handle != nullptr) { AvRevertMmThreadCharacteristics(handle); } }
            } revert{scheduling};

            ComPtr<IMMDeviceEnumerator> devices;
            check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                IID_PPV_ARGS(devices.GetAddressOf())), L"Could not find Windows audio outputs");
            const auto notifications = Microsoft::WRL::Make<OutputNotifications>();
            if (notifications == nullptr) {
                throw std::bad_alloc();
            }
            const auto& output_changed = notifications->changed();
            check(devices->RegisterEndpointNotificationCallback(notifications.Get()), L"Could not watch audio outputs");
            struct Unregister {
                IMMDeviceEnumerator& devices;
                IMMNotificationClient* notifications;
                ~Unregister() { devices.UnregisterEndpointNotificationCallback(notifications); }
            } registration{*devices.Get(), notifications.Get()};

            std::optional<AudioStream> stream;
            do {
                session->render(*devices.Get(), output_changed, stream);
                // Stop and flush on the owning thread before a new timeline can submit any samples.
            } while (stream.has_value() && stream->stop_and_reset() && next(true));
        } catch (const AudioError& failure) {
            wchar_t code[16]{};
            swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(failure.result));
            session->fail(std::wstring(failure.message) + L" (" + code + L")");
        } catch (const std::exception& failure) {
            session->fail(message(failure));
        }
        session.reset();
    }
}

void Player::run(std::stop_token stop) {
    std::shared_ptr<Session> session;
    std::unique_lock lock(_mutex);
    while (_requests.wait(lock, stop, [&] { return _session != session; })) {
        session = _session;
        lock.unlock();
        session->play(*this);
        lock.lock();
    }
}

}
