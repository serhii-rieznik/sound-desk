#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace sounddesk {

constexpr int output_rate = 48000;
constexpr size_t fft_size = 2048;
constexpr size_t spectrum_bands = 100;

struct StereoFrame {
    float left;
    float right;
};

struct MediaInfo {
    std::wstring title;
    std::wstring codec;
    int sampling_rate = 0;
    int channels = 0;
    double duration = 0;
};

enum class PlaybackState { empty, opening, buffering, playing, paused, waiting_for_output, ended, error };

struct PlaybackSnapshot {
    uint64_t session_id = 0;
    MediaInfo media;
    PlaybackState state = PlaybackState::empty;
    std::wstring error;
    double position = 0;
    bool wants_playback = false;
    uint64_t underruns = 0;
};

struct SpectrumFrame {
    uint64_t session_id = 0;
    uint64_t sample_position = 0;
    std::array<StereoFrame, fft_size> pcm{};
};

using SpectrumBands = std::array<float, spectrum_bands>;

}
