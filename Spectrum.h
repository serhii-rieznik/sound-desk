#pragma once

#include "AudioTypes.h"

#include <array>
#include <complex>

namespace sounddesk {

class SpectrumAnalyzer {
public:
    SpectrumAnalyzer();
    SpectrumBands analyze(const SpectrumFrame& frame);
    static double frequency(double fraction);

private:
    void transform(std::array<std::complex<float>, fft_size>& values) const;

    std::array<float, fft_size> _window;
    std::array<size_t, fft_size> _reversed;
    std::array<std::complex<float>, fft_size / 2> _twiddles;
    std::array<std::complex<float>, fft_size> _left;
    std::array<std::complex<float>, fft_size> _right;
    std::array<std::pair<size_t, size_t>, spectrum_bands> _bins;
    float _scale = 0;
};

}
