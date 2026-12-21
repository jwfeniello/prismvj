// Animated GIFs (docs/cpp-port-plan.md, milestone 1D): a port of
// reference/gif-playback.js. The browser composites frames with ImageDecoder; here a
// small GIF decoder (LZW plus disposal) does the same, so frames follow the
// transport clock like other clips. Works on every platform.
#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "media/image_decoder.h"

namespace prism::media {

// isGifAsset(): a .gif path, name or URL, or a data:image/gif URL.
bool isGifAsset(const std::string& path, const std::string& name, const std::string& url);

class GifAnimation {
 public:
  // Throws DecodeError on files that are not GIFs or are damaged.
  static std::unique_ptr<GifAnimation> open(const std::string& path);
  static std::unique_ptr<GifAnimation> fromBytes(std::vector<std::uint8_t> bytes);

  std::uint32_t width() const { return width_; }
  std::uint32_t height() const { return height_; }
  std::size_t frameCount() const { return frames_.size(); }
  double duration() const { return duration_; }
  const std::vector<double>& ends() const { return ends_; }
  // gifMetadata().hasAlpha, or a transparent pixel in the first frame.
  bool hasAlpha() const { return hasAlpha_; }

  // GifPlayback.frameAt(): the frame index shown at a time in seconds.
  std::size_t indexAt(double time) const;
  // The composited frame (straight RGBA, row 0 at the top). Frames decode in
  // order from the last composited one; a few recent frames stay cached.
  const std::vector<std::uint8_t>& frame(std::size_t index);
  std::vector<std::size_t> cachedFrames() const;

 private:
  struct Frame {
    std::uint32_t left = 0, top = 0, width = 0, height = 0;
    bool interlaced = false, transparent = false;
    std::uint8_t transparentIndex = 0, disposal = 0, minCodeSize = 2;
    std::vector<std::uint8_t> palette;  // RGB triples
    std::vector<std::uint8_t> data;     // LZW data, sub-blocks joined
  };
  void parse(const std::vector<std::uint8_t>& bytes);
  void draw(const Frame& frame);

  std::uint32_t width_ = 0, height_ = 0;
  std::vector<std::uint8_t> globalPalette_;
  std::vector<Frame> frames_;
  std::vector<double> ends_;
  double duration_ = 0;
  bool hasAlpha_ = false;
  // Decoder state: the canvas after frame `composed_`, and the canvas to
  // restore for "restore previous" disposal.
  std::vector<std::uint8_t> canvas_, previous_;
  std::int64_t composed_ = -1;
  std::list<std::pair<std::size_t, std::vector<std::uint8_t>>> cache_;
  std::size_t cacheLimit_ = 1;
};

}  // namespace prism::media
