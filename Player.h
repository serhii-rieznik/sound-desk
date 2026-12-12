#pragma once

#include "Editor.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace sounddesk {

struct Mp3SeekIndex;

class Player {
public:
    Player();
    explicit Player(std::function<void()> changed);
    ~Player();

    void open(std::wstring path);
    void listen(RevisionPtr audio, FrameRange range, double position, bool playing);
    void resume_source(std::shared_ptr<const Mp3SeekIndex> index);
    void toggle();
    void loop(bool enabled);
    void seek(double seconds);
    void seek(double seconds, std::shared_ptr<const Mp3SeekIndex> index);
    void volume(float gain);
    void visualize(bool visible);
    std::wstring file_path() const;
    PlaybackSnapshot snapshot() const;
    double position() const;
    bool spectrum(SpectrumFrame& frame) const;

private:
    struct Session;

    std::shared_ptr<Session> current() const;
    void replace(std::wstring path, double position, bool playing, MediaInfo info,
        std::shared_ptr<const Mp3SeekIndex> index, RevisionPtr audio, FrameRange range);
    void start_output(Session& session);
    void render(std::stop_token stop);
    void run(std::stop_token stop);

    mutable std::mutex _mutex;
    std::condition_variable_any _requests;
    std::shared_ptr<Session> _session;
    uint64_t _serial = 0;
    std::atomic<float> _gain{0.8f};
    std::atomic_bool _loop{false};
    std::atomic_bool _visualize{true};
    const std::function<void()> _on_changed;
    std::shared_ptr<Session> _pending_output;
    std::jthread _renderer;
    std::jthread _worker;
};

}
