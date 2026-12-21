// GPU-codec movies (docs/cpp-port-plan.md, milestone 1D): a port of
// reference/gpu-video/mov.js (QuickTime demux: the video sample table), snappy.js
// and hap.js (HAP frames to raw DXT/BC block data). Nothing is expanded to
// RGBA on the CPU; the blocks become compressed textures and the catalog's
// gpuVideo pass combines them.
#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace prism::media {

class MediaError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// demuxMovie(): the video track of a QuickTime/MP4 file.
struct Movie {
  std::string fourcc;
  std::uint32_t width = 0, height = 0, count = 0;
  double frameRate = 30, duration = 0;
  bool hasAudio = false;
  std::vector<std::uint64_t> offsets;
  std::vector<std::uint32_t> sizes;
  std::vector<double> times;  // count + 1 entries; times[count] is the duration
};

// Reads ranges of a file; frames are read one at a time, as the WebGL
// decoder does with Range requests.
class MediaFile {
 public:
  explicit MediaFile(const std::string& path);
  ~MediaFile();
  MediaFile(const MediaFile&) = delete;
  MediaFile& operator=(const MediaFile&) = delete;
  std::uint64_t size() const { return size_; }
  std::vector<std::uint8_t> read(std::uint64_t offset, std::uint64_t length);

 private:
  std::FILE* file_ = nullptr;
  std::uint64_t size_ = 0;
};

Movie demuxMovie(MediaFile& file);

// frameAt(): the frame displayed at `time` seconds.
std::uint32_t frameAt(const std::vector<double>& times, std::uint32_t count, double time);

// Snappy raw-block decompression into output[outputOffset...]; returns the
// number of bytes written.
std::size_t snappyDecompress(const std::uint8_t* input, std::size_t offset, std::size_t end, std::vector<std::uint8_t>& output, std::size_t outputOffset = 0);

// One compressed plane: its block format, stored (whole-block) size, picture
// extent and the block data.
struct Plane {
  std::string format;  // dxt1, dxt5, ycocg, bc7, bc4, bc5, bc6u, bc6s
  std::uint32_t width = 0, height = 0, extentWidth = 0, extentHeight = 0;
  std::vector<std::uint8_t> data;
};

// A decoded frame: planes plus how the gpuVideo pass combines them
// (rgba, rgb, ycocg, ycocg-alpha, matte, rgba-premultiplied, ycocg-planar,
// ycocg-planar-alpha).
struct VideoFrame {
  std::string layout;
  std::vector<Plane> planes;
  // Layout "yuv" (FFmpeg): planes r8, r16, rg8 or rg16 with the top row first,
  // luma then chroma (one plane of pairs, or two). yuv: three rows of
  // { luma, Cb, Cr, offset } to RGB; shift: where chroma lies, in its texture.
  std::vector<double> yuv, shift;
};

// decodeHapFrame() plus hapLayout() from decode.js.
VideoFrame decodeHapFrame(const std::vector<std::uint8_t>& bytes, std::uint32_t width, std::uint32_t height);
bool isHapFourcc(const std::string& fourcc);
bool hapHasAlpha(const std::string& fourcc);
std::size_t textureBytes(const std::string& format, std::uint32_t width, std::uint32_t height);

}  // namespace prism::media
