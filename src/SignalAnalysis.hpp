#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <complex>
#include <vector>

namespace onion {
inline constexpr double pi = 3.14159265358979323846;
struct Stereo { float left = 0, right = 0; };

class FFT {
    unsigned size;
    std::vector<unsigned> reversed;
    std::vector<std::complex<float>> roots, data;
    std::vector<float> window;
    float amplitudeScale = 1;
  public:
    explicit FFT(unsigned n) : size(n), reversed(n), roots(n / 2), data(n), window(n), magnitude(n / 2 + 1) {
        float sum = 0;
        for (unsigned i = 0; i < n; ++i) {
            window[i] = .5f - .5f * std::cos(float(2 * pi * i / n));
            sum += window[i];
            if (i)
                reversed[i] = (reversed[i >> 1] >> 1) | ((i & 1) ? n / 2 : 0);
        }
        amplitudeScale = 2 / sum;
        for (unsigned i = 0; i < n / 2; ++i)
            roots[i] = std::polar(1.f, float(-2 * pi * i / n));
    }
    std::vector<float> magnitude;
    // Pack stereo into one complex FFT and recover the two one-sided spectra.
    template<class Reader> void measure(Reader read) {
        for (unsigned i = 0; i < size; ++i) {
            const auto x = read(i);
            data[reversed[i]] = window[i] * std::complex<float>(x.left, x.right);
        }
        for (unsigned length = 2; length <= size; length *= 2)
            for (unsigned start = 0; start < size; start += length)
                for (unsigned i = 0; i < length / 2; ++i) {
                    const auto a = data[start + i];
                    const auto b = roots[i * (size / length)] * data[start + i + length / 2];
                    data[start + i] = a + b;
                    data[start + i + length / 2] = a - b;
                }
        for (unsigned i = 0; i <= size / 2; ++i) {
            const auto a = data[i], b = std::conj(data[(size - i) & (size - 1)]);
            const float scale = i == 0 || i == size / 2 ? .5f * amplitudeScale : amplitudeScale;
            // Root-mean-square across the two channel magnitudes. Opposite phase remains visible.
            magnitude[i] = std::sqrt(.25f * (std::norm(a) + std::norm(b))) * scale;
        }
    }
};

} // namespace onion
