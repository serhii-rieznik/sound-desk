#pragma once

#include "AudioTypes.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace sounddesk {

struct MediaFileStamp;
struct Mp3SeekIndex;

struct WaveformPeak {
    StereoFrame low{1, 1};
    StereoFrame high{-1, -1};

    void include(std::span<const StereoFrame> samples);
    void merge(const WaveformPeak& peak);
};

struct WaveformData {
    std::vector<WaveformPeak> peaks;
    std::shared_ptr<const Mp3SeekIndex> seek_index;
    std::shared_ptr<const MediaFileStamp> source;
    uint64_t frames = 0;
    uint64_t frames_per_peak = 1;
    bool mono = false;
    bool complete = false;
    bool failed = false;
};

class WaveformLoader {
public:
    WaveformLoader();
    explicit WaveformLoader(std::function<void()> changed);
    ~WaveformLoader();

    void open(std::wstring path);
    void recheck();
    std::shared_ptr<const WaveformData> snapshot() const;

private:
    struct Request {
        explicit Request(std::wstring path) : path(std::move(path)) {}

        const std::wstring path;
        std::atomic_bool canceled{false};
    };

    void run(std::stop_token stop);
    std::shared_ptr<const WaveformData> scan(const std::shared_ptr<Request>& request, const MediaFileStamp* stamp);
    void publish(const std::shared_ptr<Request>& request, std::shared_ptr<const WaveformData> snapshot);

    mutable std::mutex _mutex;
    std::condition_variable_any _requests;
    std::shared_ptr<Request> _request;
    bool _recheck = false;
    std::shared_ptr<const WaveformData> _snapshot;
    const std::function<void()> _on_changed;
    std::jthread _worker;
};

}
