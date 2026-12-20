// Records the program to a movie file (record.start, milestone 1G), instead of
// the MediaRecorder the Electron app uses: H.264 and AAC in MP4, ProRes 422 HQ
// or HAP with PCM in QuickTime, through libavcodec. Encoding runs on its own
// thread; when it cannot keep up frames are dropped (and counted), never the
// engine's. Built only with PRISM_HAS_FFMPEG.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace prism::media {

struct RecorderOptions {
  std::string path;              // written as a hidden ".<name>.part" beside it until finish()
  std::string format = "h264";   // h264 (.mp4), prores or hap (.mov)
  std::uint32_t width = 0, height = 0;
  double fps = 60;
  bool audio = true;             // 48 kHz stereo
};

class Recorder {
 public:
  // Throws std::runtime_error when the file or an encoder cannot be opened.
  explicit Recorder(const RecorderOptions& options);
  ~Recorder();  // finishes
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  // Frame number `index` at the options' rate: RGBA, opaque, bottom row first
  // (Device::readPixels). Skipped numbers repeat the frame before; a number
  // already written is ignored. Other sizes are scaled.
  void video(std::vector<std::uint8_t> pixels, std::uint32_t width, std::uint32_t height, std::int64_t index);
  // The buffer of a frame that has been encoded, to fill again; empty when none is free.
  std::vector<std::uint8_t> spare();
  // The number the next frame must reach to be written.
  std::int64_t nextIndex() const;
  // Interleaved stereo at 48 kHz, following what came before.
  void audio(const float* samples, std::size_t frames);
  std::uint64_t audioFrames() const;  // received so far

  struct Result {
    std::string path, error;  // error: what went wrong, "" when all is written
    std::uint64_t frames = 0, dropped = 0;
    double seconds = 0;
  };
  // Encodes what is queued, completes the file and gives it its name. Once.
  Result finish();
  // Why encoding stopped, or "".
  std::string error() const;
  std::uint64_t frames() const;
  std::uint64_t dropped() const;

  static const char* extension(const std::string& format);  // ".mp4" or ".mov"; null when unknown

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prism::media
