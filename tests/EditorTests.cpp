#include "Decoder.h"
#include "Editor.h"
#include "Player.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <stdexcept>

using namespace sounddesk;
using namespace std::chrono_literals;

namespace {

void require(bool ok, const char* message) {
    if (ok == false) {
        throw std::runtime_error(message);
    }
}

template<typename Condition>
void wait_until(Condition ready) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (ready() == false) {
        require(std::chrono::steady_clock::now() < deadline, "Timed out");
        std::this_thread::sleep_for(5ms);
    }
}

bool equal(StereoFrame a, StereoFrame b) {
    return (a.left == b.left) && (a.right == b.right);
}

void verify_peaks(std::span<const StereoFrame> samples, const WaveformData& data) {
    require(data.frames == samples.size(), "Waveform length changed");
    for (const auto& peak : data.peaks) {
        const auto count = std::min(samples.size(), data.frames_per_peak);
        require(count > 0, "Empty waveform bucket");
        WaveformPeak expected;
        for (const auto& sample : samples.first(count)) {
            const StereoFrame clipped{std::clamp(sample.left, -1.f, 1.f), std::clamp(sample.right, -1.f, 1.f)};
            expected.merge({clipped, clipped});
        }
        require(equal(peak.low, expected.low) && equal(peak.high, expected.high), "Waveform peak mismatch");
        samples = samples.subspan(count);
    }
    require(samples.empty(), "Missing waveform samples");
}

void verify(const std::wstring& path, const std::wstring& output, bool tone) {
    const std::atomic_bool canceled{false};
    WaveformLoader waveform;
    waveform.open(path);
    wait_until([&] {
        const auto data = waveform.snapshot();
        return data && (data->complete || data->failed);
    });
    const auto original = Revision::open(path, waveform.snapshot(), canceled);
    auto hydrated = std::make_shared<WaveformData>(*waveform.snapshot());
    auto stamp = std::make_shared<MediaFileStamp>(*hydrated->source);
    hydrated->source = stamp;
    ++stamp->change_time;
    require(Revision::open(path, hydrated, canceled)->whole() == original->whole(), "Metadata-only update blocked editing");
    ++stamp->write_time;
    bool stale = false;
    try {
        Revision::open(path, hydrated, canceled);
    } catch (const std::runtime_error&) {
        stale = true;
    }
    require(stale, "Modified file accepted as original");
    const auto frames = original->whole().size();
    require(frames >= output_rate, "Expected at least one second of audio");
    const FrameRange range{frames / 8 + 3, 7 * frames / 8 - 1};
    const FrameRange overlap{range.first + 29, frames - 13};
    const auto normal = original->normalize(range, -6, canceled);
    const auto shifted = normal->pitch(overlap, 12, std::nullopt, canceled);
    const auto preview = normal->pitch(overlap, 12, normal->preview_range(overlap, 0), canceled);
    const auto detail = shifted->detail({range.first, range.first + 113}, canceled);
    require(detail->peaks.size() == 113, "Incorrect zoomed peak count");

    std::vector<StereoFrame> dry(frames), wet(frames), adjusted(frames), audition(frames);
    original->read(0, dry);
    normal->read(0, adjusted);
    shifted->read(0, wet);
    preview->read(0, audition);
    verify_peaks(dry, *original->waveform());
    verify_peaks(adjusted, *normal->waveform());
    verify_peaks(wet, *shifted->waveform());
    verify_peaks(std::span(wet).subspan(range.first, 113), *detail);
    float peak = 0;
    int crossings = 0;
    for (size_t i = 0; i < frames; ++i) {
        if ((i < range.first) || (i >= range.end)) {
            require(equal(dry[i], adjusted[i]), "Normalization escaped selection");
        } else {
            peak = std::max({peak, std::abs(adjusted[i].left), std::abs(adjusted[i].right)});
            require(std::abs(adjusted[i].left * dry[i].right - adjusted[i].right * dry[i].left) < 1e-6,
                "Channel balance changed");
        }
        if ((i < overlap.first) || (i >= overlap.end)) {
            require(equal(adjusted[i], wet[i]), "Pitch escaped selection");
        }
        if (i < (overlap.first + 7 * output_rate)) {
            require(equal(wet[i], audition[i]), "Preview does not match applied effect");
        }
        if ((i >= (frames / 4)) && (i < (3 * frames / 4)) && (wet[i - 1].left <= 0) && (wet[i].left > 0)) {
            ++crossings;
        }
    }
    require(std::abs(peak - std::pow(10., -6. / 20)) < 1e-6, "Wrong peak");
    const auto hz = 2. * crossings * output_rate / frames;
    if (tone) {
        require(std::abs(hz - 880) < 2, "Incorrect octave shift");
        const auto from_cursor = original->preview_range({}, 2.5);
        require(from_cursor == FrameRange{120000, 504000}, "Preview missed the playhead or eight-second limit");
        const FrameRange selection{24001, 72003};
        require(original->preview_range(selection, 9.5) == selection, "Preview escaped the selection");
        const auto tail = original->preview_range({}, 9.5);
        require(tail == FrameRange{456000, frames}, "Preview missed the end of the file");
        require(original->preview_range({}, 12).size() == 0, "End-of-track preview restarted the file");
        const auto late = original->pitch(original->whole(), 12, tail, canceled);
        late->read(0, audition);
        require(std::equal(dry.begin(), dry.begin() + tail.first, audition.begin(), equal),
            "Pitch preview processed audio before the playhead");
        int shifted_cycles = 0;
        for (size_t i = tail.first + 1; i < tail.end; ++i) {
            if ((audition[i - 1].left <= 0) && (audition[i].left > 0)) {
                ++shifted_cycles;
            }
        }
        require(std::abs(static_cast<double>(shifted_cycles) * output_rate / tail.size() - 880) < 3,
            "Pitch preview did not process the audio at the playhead");
        const auto lower = original->pitch(original->whole(), -11.5, std::nullopt, canceled);
        lower->read(0, audition);
        int cycles = 0;
        for (size_t i = frames / 4; i < (3 * frames / 4); ++i) {
            if ((audition[i - 1].left <= 0) && (audition[i].left > 0)) {
                ++cycles;
            }
        }
        require(std::abs(2. * cycles * output_rate / frames - 440 * std::exp2(-11.5 / 12)) < 2, "Incorrect fine shift");
    }

    const auto tiny = shifted->pitch({frames - 5, frames}, -0.5, std::nullopt, canceled);
    require(tiny->whole() == original->whole(), "Short edit changed length");
    shifted->save(output, canceled);
    bool refused = false;
    try {
        original->save(output, canceled);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    require(refused, "Overwrote an existing WAV");
    Decoder decoded(output, canceled, 0);
    uint64_t cursor = 0;
    for (;;) {
        const auto block = decoded.read();
        if (block.empty()) {
            break;
        }
        require(((cursor + block.size()) <= frames) && std::equal(block.begin(), block.end(), wet.begin() + cursor, equal),
            "Export changed samples");
        cursor += block.size();
    }
    require(cursor == frames, "Export changed duration");
    const std::atomic_bool stop{true};
    const auto aborted = output + L".aborted.wav";
    bool stopped = false;
    try {
        shifted->save(aborted, stop);
    } catch (const std::runtime_error&) {
        stopped = true;
    }
    require(stopped && (std::filesystem::exists(aborted) == false), "Canceled save published audio");
    std::printf("Verified %llu frames, peak %.6f, left %.2f Hz\n", static_cast<unsigned long long>(frames), peak, hz);

    if (tone) {
        Player player;
        player.volume(0);
        player.open(path);
        wait_until([&] { return player.snapshot().state == PlaybackState::playing; });
        SpectrumFrame spectrum;
        for (const double target : {7.5625, 1.125}) {
            player.seek(.25);
            player.seek(target);
            wait_until([&] { return player.spectrum(spectrum) && (spectrum.sample_position >= fft_size); });
            const auto state = player.snapshot();
            const auto end = static_cast<uint64_t>(target * output_rate) + spectrum.sample_position;
            require((state.state == PlaybackState::playing) && (state.position > target) &&
                (spectrum.session_id == state.session_id) && (end <= dry.size()) &&
                std::equal(spectrum.pcm.begin(), spectrum.pcm.end(), dry.begin() + (end - fft_size), equal),
                "Rapid seek played samples from the wrong position");
        }
        player.listen(shifted, shifted->whole(), 0.5, false);
        wait_until([&] { return player.spectrum(spectrum); });
        require(std::equal(spectrum.pcm.begin(), spectrum.pcm.end(), wet.begin() + output_rate / 2, equal),
            "Paused spectrum missed applied edit");
        player.seek(.75);
        wait_until([&] { return player.spectrum(spectrum); });
        require(std::equal(spectrum.pcm.begin(), spectrum.pcm.end(), wet.begin() + 3 * output_rate / 4, equal),
            "Seek discarded applied edit");
        player.loop(true);
        player.listen(shifted, {24000, 30000}, .5, true);
        wait_until([&] { return player.snapshot().state == PlaybackState::playing; });
        std::this_thread::sleep_for(600ms);
        const auto state = player.snapshot();
        require((state.state == PlaybackState::playing) && (state.position >= .5) && (state.position <= .625) &&
            (state.underruns == 0), "Selection loop drifted");
        player.loop(false);
        wait_until([&] { return player.snapshot().state == PlaybackState::ended; });
    }
}

}

int wmain(int argc, wchar_t** argv) try {
    require(argc >= 3, "Expected an input and new WAV destination");
    const StereoFrame edges[]{{std::numeric_limits<float>::infinity(), -2.f},
        {0.25f, std::numeric_limits<float>::quiet_NaN()}, {1.5f, -0.5f}};
    WaveformPeak peak;
    peak.include(std::span(edges).first(2));
    require(equal(peak.low, {0, -1}) && equal(peak.high, {0.25f, 0}), "Nonfinite samples changed the peaks");
    peak.include(std::span(edges).last(1));
    require(equal(peak.low, {0, -1}) && equal(peak.high, {1, 0}), "Nonfinite or clipped peaks");
    verify(argv[1], argv[2], argc == 4);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
