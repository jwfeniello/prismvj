// Movies in codecs the GPU path does not read (H.264, HEVC, ProRes, VP9, ...)
// through FFmpeg (docs/cpp-port-plan.md, milestone 1D): libavformat demuxes,
// libavcodec decodes, libswscale converts to RGBA. Frames are addressed by
// index like HAP and DXV, so the same prefetcher plays them. Built only with
// PRISM_HAS_FFMPEG (CMake: PRISM_FFMPEG_DIR).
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
  explicit FfmpegVideo(const std::string& path);
  ~FfmpegVideo();
  FfmpegVideo(const FfmpegVideo&) = delete;
  FfmpegVideo& operator=(const FfmpegVideo&) = delete;

  // count frames at a constant rate; fourcc is the codec name ("h264", ...).
  const Movie& movie() const { return movie_; }
  const std::string& codec() const { return codec_; }
  bool hasAlpha() const { return alpha_; }
  // Frame `index` as layout "raw-rgba": one plane of width * height * 4
  // bytes, straight alpha, bottom row first (the compositor's texture order).
  // Thread-safe; sequential indices decode without seeking.
  VideoFrame decode(std::size_t index);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  Movie movie_;
  std::string codec_;
  bool alpha_ = false;
  std::mutex mutex_;
};

}  // namespace prism::media
