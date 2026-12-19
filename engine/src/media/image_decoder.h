// Still images for image clips and masks (docs/cpp-port-plan.md, milestone
// 1D; masks need them in 1B). Windows decodes through WIC, which reads PNG,
// JPEG, BMP, GIF (first frame), TIFF and, with the system codecs, WebP. Linux
// and macOS decode through FFmpeg once it arrives in 1D.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace prism::media {

struct Image {
  std::uint32_t width = 0, height = 0;
  std::vector<std::uint8_t> rgba;  // straight alpha, row 0 at the top
  bool hasAlpha = false;           // some pixel has alpha below 255 (_hasTransparency)
};

class DecodeError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Throws DecodeError with a reason on failure. Images larger than 16384 pixels
// per side are refused.
Image decodeImage(const std::string& path);
// The same from encoded bytes in memory (PNG, JPEG, ...), and from a
// data:image/...;base64 URL (bundled ISF images).
Image decodeImageBytes(const std::uint8_t* data, std::size_t size);
Image decodeDataUrl(const std::string& url);

}  // namespace prism::media
