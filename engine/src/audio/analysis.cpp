#include "audio/analysis.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "audio/fft.h"

namespace prism::audio {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kMinDb = -90, kMaxDb = -15, kSmoothing = 0.5;
constexpr std::size_t kBins = kTapFrames / 2;

std::uint8_t byte(double value) { return static_cast<std::uint8_t>(std::clamp(std::floor(value), 0.0, 255.0)); }
}  // namespace

Analyser::Analyser() : wave_(kTapFrames, 128), bins_(kBins, 0) {}

void Analyser::read(const std::array<float, kTapFrames>& samples) {
  static const auto window = [] {
    std::array<float, kTapFrames> w;
    for (std::size_t i = 0; i < w.size(); ++i) {
      const double x = static_cast<double>(i) / kTapFrames;
      w[i] = static_cast<float>(0.42 - 0.5 * std::cos(2 * kPi * x) + 0.08 * std::cos(4 * kPi * x));
    }
    return w;
  }();
  std::array<std::complex<float>, kTapFrames> z;
  for (std::size_t i = 0; i < kTapFrames; ++i) {
    z[i] = samples[i] * window[i];
    wave_[i] = byte(128 * (1 + static_cast<double>(samples[i])));
  }
  fft(z, false);
  for (std::size_t i = 0; i < kBins; ++i) {
    smoothed_[i] = static_cast<float>(kSmoothing * smoothed_[i] + (1 - kSmoothing) * std::abs(z[i]) / kTapFrames);
    const double db = smoothed_[i] > 0 ? 20 * std::log10(smoothed_[i]) : -1000;
    bins_[i] = byte(255 / (kMaxDb - kMinDb) * (db - kMinDb));
  }
  // 64 bands, the loudest bin of each.
  for (std::size_t band = 0; band < kBands; ++band) {
    const auto edge = [](std::size_t i) { return 20 * std::pow(1000.0, static_cast<double>(i) / kBands) / (kSampleRate / 2.0) * kBins; };
    const auto start = std::min(kBins - 1, static_cast<std::size_t>(std::floor(edge(band))));
    const auto end = std::min(kBins, std::max(start + 1, static_cast<std::size_t>(std::ceil(edge(band + 1)))));
    bands_[band] = static_cast<float>(*std::max_element(bins_.begin() + static_cast<std::ptrdiff_t>(start), bins_.begin() + static_cast<std::ptrdiff_t>(end)) / 255.0);
  }
}

void Analysis::subscribe(std::vector<std::string> sources) {
  std::set<std::string> seen;
  sources_.clear();
  for (std::string& source : sources)
    if (sources_.size() < 64 && seen.insert(source).second) sources_.push_back(std::move(source));
  for (auto it = analysers_.begin(); it != analysers_.end();) it = it->first == "composition|" || seen.count(it->first) ? std::next(it) : analysers_.erase(it);
  for (const std::string& source : sources_) analysers_.try_emplace(source);
}

void Analysis::read(Mixer& mixer, const std::array<float, kTapFrames>* external) {
  std::vector<std::string> taps;
  for (const auto& [source, analyser] : analysers_) taps.push_back(source);
  mixer.setTaps(taps);
  std::array<float, kTapFrames> samples;
  for (auto& [source, analyser] : analysers_) {
    if (source.rfind("external|", 0) == 0) { if (external) samples = *external; else samples.fill(0); }
    else mixer.readTap(source, samples);
    analyser.read(samples);
  }
  const auto& bands = composition().bands();
  const auto level = [&](std::size_t from, std::size_t to) {
    double sum = 0;
    for (std::size_t i = from; i < to; ++i) sum += bands[i];
    return sum / static_cast<double>(to - from);
  };
  levels_ = {level(0, 19), level(19, 45), level(45, kBands), level(0, kBands)};
}

std::vector<std::pair<std::string, std::array<float, kBands>>> Analysis::spectra() const {
  std::vector<std::pair<std::string, std::array<float, kBands>>> out;
  for (const std::string& source : sources_) out.emplace_back(source, analysers_.at(source).bands());
  return out;
}

}  // namespace prism::audio
