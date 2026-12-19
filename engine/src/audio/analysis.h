// Audio analysis (milestone 1E), after LiveEngine._analyser() and
// _analyseAudio(): an AnalyserNode (2048 samples, Blackman window, smoothing
// 0.5, -90..-15 dB) on the composition and on the sources the UI subscribed
// to, read once per engine frame as 64 log-spaced bands from 20 Hz to 20 kHz.
// The composition also feeds the shaders' uAudio and ISF audio inputs.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "audio/mixer.h"

namespace prism::audio {

constexpr std::size_t kBands = 64;

// AnalyserNode.getByteTimeDomainData / getByteFrequencyData on one tap.
class Analyser {
 public:
  Analyser();
  void read(const std::array<float, kTapFrames>& samples);
  const std::vector<std::uint8_t>& wave() const { return wave_; }  // 2048 bytes, 128 is silence
  const std::vector<std::uint8_t>& bins() const { return bins_; }  // 1024 bytes, 0..24 kHz
  const std::array<float, kBands>& bands() const { return bands_; }

 private:
  std::array<float, kTapFrames / 2> smoothed_{};
  std::vector<std::uint8_t> wave_, bins_;
  std::array<float, kBands> bands_{};
};

class Analysis {
 public:
  // "composition|", "layer|<id>", "group|<id>" or "clip|<id>", as
  // animationSpectrumRequests() names them; at most 64.
  void subscribe(std::vector<std::string> sources);
  // Reads every source from the mixer, once per frame; "external|" from
  // `external` (an AudioInput's tap), silence without it.
  void read(Mixer& mixer, const std::array<float, kTapFrames>* external = nullptr);
  bool wants(const std::string& source) const { return analysers_.count(source) > 0; }
  // Low, middle, high and overall level of the composition (uAudio).
  const std::array<double, 4>& levels() const { return levels_; }
  const Analyser& composition() const { return analysers_.at("composition|"); }
  // The subscribed spectra, in subscription order.
  std::vector<std::pair<std::string, std::array<float, kBands>>> spectra() const;

 private:
  std::vector<std::string> sources_;
  std::map<std::string, Analyser> analysers_{{"composition|", Analyser()}};
  std::array<double, 4> levels_{};
};

}  // namespace prism::audio
