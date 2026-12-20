// Movies in codecs the GPU path does not read (H.264, HEVC, ProRes, VP9, ...)
// through FFmpeg (docs/cpp-port-plan.md, milestone 1D): libavformat demuxes,
// libavcodec decodes, on the graphics card (D3D11VA) where that is allowed
// and the card knows the codec. YUV frames stay YUV: a shader converts them.
// Frames are addressed by index like HAP and DXV, so the same prefetcher
// plays them. Going backwards, a stretch of frames before the wanted one is
// kept from each pass forwards, so long keyframe intervals play in reverse.
// Built only with PRISM_HAS_FFMPEG (CMake: PRISM_FFMPEG_DIR).
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "media/hap.h"

namespace prism::media {

class FfmpegVideo {
 public:
  // Opens the first video stream. Throws MediaError.
  explicit FfmpegVideo(const std::string& path, bool hardware = false);
  ~FfmpegVideo();
  FfmpegVideo(const FfmpegVideo&) = delete;
  FfmpegVideo& operator=(const FfmpegVideo&) = delete;

  // count frames at a constant rate; fourcc is the codec name ("h264", ...).
  const Movie& movie() const { return movie_; }
  const std::string& codec() const { return codec_; }
  bool hardware() const { return hardware_; }  // decoded on the graphics card
  // How many frames a pass keeps for going backwards.
  std::size_t backwardFrames() const { return backward_; }
  bool hasAlpha() const { return alpha_; }
  // Frame `index` as layout "yuv" (VideoFrame), or for other pixel formats as
  // "raw-rgba": one plane of width * height * 4 bytes, straight alpha, bottom
  // row first (the compositor's texture order).
  // Thread-safe; sequential indices decode without seeking.
  VideoFrame decode(std::size_t index);

 private:
  struct Impl;
  void open(const std::string& path, bool hardware);
  std::unique_ptr<Impl> impl_;
  Movie movie_;
  std::string codec_;
  bool alpha_ = false, hardware_ = false;
  std::size_t backward_ = 0;
  std::mutex mutex_;
};

}  // namespace prism::media
