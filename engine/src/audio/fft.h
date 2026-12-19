// An in-place radix-2 FFT of N complex values (a power of two), unscaled in
// both directions.
#pragma once

#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <utility>

namespace prism::audio {

template <std::size_t N>
void fft(std::array<std::complex<float>, N>& data, bool inverse) {
  static_assert(N >= 2 && (N & (N - 1)) == 0);
  static const auto twiddles = [] {
    std::array<std::complex<float>, N / 2> table;
    for (std::size_t i = 0; i < table.size(); ++i) table[i] = std::polar(1.0f, static_cast<float>(-2 * 3.14159265358979323846 * static_cast<double>(i) / N));
    return table;
  }();
  for (std::size_t i = 1, j = 0; i < N; ++i) {
    std::size_t bit = N >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(data[i], data[j]);
  }
  for (std::size_t length = 2; length <= N; length *= 2) {
    const std::size_t step = N / length;
    for (std::size_t i = 0; i < N; i += length)
      for (std::size_t k = 0; k < length / 2; ++k) {
        const std::complex<float> w = inverse ? std::conj(twiddles[k * step]) : twiddles[k * step];
        const std::complex<float> a = data[i + k], b = data[i + k + length / 2];
        const std::complex<float> t(b.real() * w.real() - b.imag() * w.imag(), b.real() * w.imag() + b.imag() * w.real());
        data[i + k] = a + t;
        data[i + k + length / 2] = a - t;
      }
  }
}

}  // namespace prism::audio
