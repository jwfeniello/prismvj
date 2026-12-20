// A clip's audio for the mixer (docs/cpp-port-plan.md, milestone 1E): the
// first audio stream of a movie (its own soundtrack, HAP/DXV included) or of
// a paired audio file, decoded once by FFmpeg to 48 kHz stereo and kept as
// 16-bit samples. Without PRISM_HAS_FFMPEG load() and probe() throw.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace prism::audio {

constexpr int kSampleRate = 48000;

class AudioTrack {
 public:
  // Throws std::runtime_error without an audio stream, or for tracks longer
  // than maxSeconds (memory: 192 KB a second).
  static AudioTrack load(const std::string& path, double maxSeconds = 20 * 60);
  // The length in seconds from the file's headers (0 when it does not say).
  // Throws like load().
  static double probe(const std::string& path);
  // From samples (tests): interleaved stereo at kSampleRate.
  static AudioTrack fromSamples(std::vector<std::int16_t> interleaved);

  std::size_t frames() const { return samples_.size() / 2; }
  double duration() const { return static_cast<double>(frames()) / kSampleRate; }
  // The loudest sample of each of `buckets` equal parts, 0..255, against the
  // loudest of the whole track (a waveform to draw).
  std::vector<std::uint8_t> peaks(std::size_t buckets) const;
  // Linear interpolation between frames; silence outside the track.
  void read(double frame, float& left, float& right) const;

 private:
  std::vector<std::int16_t> samples_;  // interleaved L R
};

}  // namespace prism::audio
