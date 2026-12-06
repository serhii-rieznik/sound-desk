#include "Spectrum.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sounddesk {

SpectrumAnalyzer::SpectrumAnalyzer() {
    float sum = 0;
    for (size_t sample = 0; sample < fft_size; ++sample) {
        const auto angle = 2 * std::numbers::pi_v<float> * static_cast<float>(sample) / (fft_size - 1);
        _window[sample] = 0.5f * (1 - std::cos(angle));
        sum += _window[sample];

        size_t reversed = 0;
        for (size_t bit = 1, index = sample; bit < fft_size; bit *= 2, index /= 2) {
            reversed = 2 * reversed + index % 2;
        }
        _reversed[sample] = reversed;
    }
    _scale = 2 / sum;
    for (size_t bin = 0; bin < _twiddles.size(); ++bin) {
        _twiddles[bin] = std::polar(1.f, -2 * std::numbers::pi_v<float> * static_cast<float>(bin) / fft_size);
    }
    for (size_t band = 0; band < _bins.size(); ++band) {
        const double left = frequency((band - 0.5) / (_bins.size() - 1));
        const double right = frequency((band + 0.5) / (_bins.size() - 1));
        constexpr double bins_per_hz = static_cast<double>(fft_size) / output_rate;
        _bins[band] = {static_cast<size_t>(std::lround(left * bins_per_hz)),
            static_cast<size_t>(std::lround(right * bins_per_hz))};
    }
}

double SpectrumAnalyzer::frequency(double fraction) { return 20 * std::pow(1000.0, std::clamp(fraction, 0., 1.)); }

void SpectrumAnalyzer::transform(std::array<std::complex<float>, fft_size>& values) const {
    for (size_t block = 2; block <= fft_size; block *= 2) {
        const size_t half = block / 2;
        const size_t stride = fft_size / block;
        for (size_t start = 0; start < fft_size; start += block) {
            for (size_t offset = 0; offset < half; ++offset) {
                const auto even = values[start + offset];
                const auto odd = values[start + half + offset] * _twiddles[offset * stride];
                values[start + offset] = even + odd;
                values[start + half + offset] = even - odd;
            }
        }
    }
}

SpectrumBands SpectrumAnalyzer::analyze(const SpectrumFrame& frame) {
    for (size_t index = 0; index < fft_size; ++index) {
        _left[_reversed[index]] = frame.pcm[index].left * _window[index];
        _right[_reversed[index]] = frame.pcm[index].right * _window[index];
    }
    transform(_left);
    transform(_right);

    SpectrumBands levels;
    for (size_t band = 0; band < levels.size(); ++band) {
        float power = 0;
        const auto [first, last] = _bins[band];
        for (size_t bin = first; bin <= last; ++bin) {
            power = std::max(power, (std::norm(_left[bin]) + std::norm(_right[bin])) / 2);
        }
        const float dbfs = 10 * std::log10(std::max(power * _scale * _scale, 1e-12f));
        levels[band] = std::clamp((dbfs + 72) / 72, 0.f, 1.f);
    }
    return levels;
}

}
