#include "Waveform.h"
#include "Decoder.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>
#include <xmmintrin.h>

namespace sounddesk {
namespace {

constexpr size_t peak_limit = 8192;

float display_sample(float sample) {
    return std::isfinite(sample) ? std::clamp(sample, -1.0f, 1.0f) : 0.0f;
}

}

void WaveformPeak::include(std::span<const StereoFrame> samples) {
    // Reduce two stereo frames per lane pair, then clamp once for the entire bucket.
    static_assert((2 * sizeof(StereoFrame)) == sizeof(__m128));
    __m128 lows = _mm_set1_ps(1.f);
    __m128 highs = _mm_set1_ps(-1.f);
    size_t i = 0;
    for (; (i + 1) < samples.size(); i += 2) {
        __m128 pair;
        std::memcpy(&pair, &samples[i], sizeof(pair));
        const auto magnitude = _mm_andnot_ps(_mm_set1_ps(-0.f), pair);
        const auto finite = _mm_and_ps(pair, _mm_cmple_ps(magnitude, _mm_set1_ps(FLT_MAX)));
        lows = _mm_min_ps(lows, finite);
        highs = _mm_max_ps(highs, finite);
    }
    lows = _mm_max_ps(_mm_set1_ps(-1.f), _mm_min_ps(lows, _mm_movehl_ps(lows, lows)));
    highs = _mm_min_ps(_mm_set1_ps(1.f), _mm_max_ps(highs, _mm_movehl_ps(highs, highs)));
    WaveformPeak peak;
    std::memcpy(&peak.low, &lows, sizeof(peak.low));
    std::memcpy(&peak.high, &highs, sizeof(peak.high));
    if (i < samples.size()) {
        const StereoFrame tail{display_sample(samples[i].left), display_sample(samples[i].right)};
        peak.merge({tail, tail});
    }
    merge(peak);
}

void WaveformPeak::merge(const WaveformPeak& peak) {
    low.left = std::min(low.left, peak.low.left);
    low.right = std::min(low.right, peak.low.right);
    high.left = std::max(high.left, peak.high.left);
    high.right = std::max(high.right, peak.high.right);
}

WaveformLoader::WaveformLoader() : WaveformLoader(std::function<void()>{}) {}

WaveformLoader::WaveformLoader(std::function<void()> changed)
    : _on_changed(std::move(changed)), _worker([this](std::stop_token stop) { run(stop); }) {}

WaveformLoader::~WaveformLoader() {
    _worker.request_stop();
    std::lock_guard lock(_mutex);
    if (_request != nullptr) {
        _request->canceled.store(true, std::memory_order_relaxed);
        CancelSynchronousIo(_worker.native_handle());
    }
}

void WaveformLoader::open(std::wstring path) {
    auto next = std::make_shared<Request>(std::move(path));
    std::lock_guard lock(_mutex);
    if (_request != nullptr) {
        _request->canceled.store(true, std::memory_order_relaxed);
        CancelSynchronousIo(_worker.native_handle());
    }
    _request = std::move(next);
    _snapshot.reset();
    _requests.notify_one();
}

void WaveformLoader::recheck() {
    // Seeking and replay reopen the same path. Revalidate it without interrupting a scan.
    std::lock_guard lock(_mutex);
    if (_snapshot != nullptr) {
        _recheck = true;
        _requests.notify_one();
    }
}

std::shared_ptr<const WaveformData> WaveformLoader::snapshot() const {
    std::lock_guard lock(_mutex);
    return _snapshot;
}

void WaveformLoader::publish(const std::shared_ptr<Request>& request, std::shared_ptr<const WaveformData> snapshot) {
    {
        std::lock_guard lock(_mutex);
        if ((_request != request) || request->canceled.load(std::memory_order_relaxed)) {
            return;
        }
        if (_snapshot == snapshot) {
            return;
        }
        _snapshot = std::move(snapshot);
    }
    if (_on_changed) {
        _on_changed();
    }
}

std::shared_ptr<const WaveformData> WaveformLoader::scan(const std::shared_ptr<Request>& request, const MediaFileStamp* stamp) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;

    WaveformData data;
    try {
        Decoder decoder(request->path, request->canceled, 0);
        data.mono = decoder.info().channels == 1;
        data.peaks.reserve(peak_limit);
        uint64_t remaining = 0;
        auto publish_at = Clock::now() + 50ms;
        while (request->canceled.load(std::memory_order_relaxed) == false) {
            const auto samples = decoder.read();
            if (samples.empty()) {
                if ((stamp != nullptr) && (request->canceled.load(std::memory_order_relaxed) == false)) {
                    data.seek_index = decoder.mp3_seek_index(*stamp);
                    data.source = std::make_shared<MediaFileStamp>(*stamp);
                }
                data.complete = true;
                break;
            }
            auto pending = samples;
            while (pending.empty() == false) {
                if (remaining == 0) {
                    // Coarsen adjacent buckets together so the full timeline stays in bounded memory.
                    if (data.peaks.size() == peak_limit) {
                        for (size_t i = 0; i < peak_limit / 2; ++i) {
                            auto combined = data.peaks[2 * i];
                            combined.merge(data.peaks[2 * i + 1]);
                            data.peaks[i] = combined;
                        }
                        data.peaks.resize(peak_limit / 2);
                        data.frames_per_peak *= 2;
                    }
                    data.peaks.emplace_back();
                    remaining = data.frames_per_peak;
                }
                const auto count = std::min(pending.size(), remaining);
                data.peaks.back().include(pending.first(count));
                pending = pending.subspan(count);
                remaining -= count;
            }
            data.frames += samples.size();
            const auto now = Clock::now();
            if (now >= publish_at) {
                publish(request, std::make_shared<WaveformData>(data));
                publish_at = now + 150ms;
            }
        }
    } catch (const std::exception&) {
        data.failed = true;
    }
    if (request->canceled.load(std::memory_order_relaxed)) {
        return {};
    }
    return std::make_shared<WaveformData>(std::move(data));
}

void WaveformLoader::run(std::stop_token stop) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::shared_ptr<Request> request;
    std::optional<MediaFileStamp> cached_stamp;
    std::shared_ptr<const WaveformData> cached;
    std::unique_lock lock(_mutex);
    while (_requests.wait(lock, stop, [&] { return (_request != request) || _recheck; })) {
        _recheck = false;
        request = _request;
        lock.unlock();
        const auto stamp = media_file_stamp(request->path);
        if (stamp && (stamp == cached_stamp)) {
            publish(request, cached);
        } else {
            publish(request, nullptr);
            if (auto result = scan(request, stamp ? &*stamp : nullptr)) {
                // Only reuse a completed waveform when the file stayed unchanged during decoding.
                if (result->complete && (result->frames > 0) && stamp && (media_file_stamp(request->path) == stamp)) {
                    cached_stamp = stamp;
                    cached = result;
                }
                publish(request, std::move(result));
            }
        }
        lock.lock();
    }
}

}
