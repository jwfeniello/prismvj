#include "media/gif.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <regex>

#ifdef _WIN32
#include <windows.h>
#endif

namespace prism::media {

namespace {
bool endsWithGif(const std::string& value) {
  static const std::regex pattern(R"(\.gif(?:[?#]|$))", std::regex::icase);
  return std::regex_search(value, pattern);
}

std::vector<std::uint8_t> readFile(const std::string& path) {
#ifdef _WIN32
  const int size = MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), nullptr, 0);
  std::wstring wide(static_cast<std::size_t>(std::max(0, size)), L'\0');
  if (size > 0) MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), wide.data(), size);
  FILE* file = _wfopen(wide.c_str(), L"rb");
#else
  FILE* file = std::fopen(path.c_str(), "rb");
#endif
  if (!file) throw DecodeError("Cannot open " + path + ".");
  std::vector<std::uint8_t> bytes;
  std::array<std::uint8_t, 65536> buffer{};
  std::size_t count;
  while ((count = std::fread(buffer.data(), 1, buffer.size(), file)) > 0) {
    bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(count));
    if (bytes.size() > (512u << 20)) { std::fclose(file); throw DecodeError("The GIF is larger than 512 MB."); }
  }
  std::fclose(file);
  return bytes;
}

// GIF LZW: variable-width codes (minimum code size + 1, growing to 12 bits),
// clear and end codes, and a table of prefix/suffix pairs.
void decodeLzw(const std::vector<std::uint8_t>& data, int minCodeSize, std::vector<std::uint8_t>& out, std::size_t pixels) {
  if (minCodeSize < 2 || minCodeSize > 11) throw DecodeError("The GIF frame has an invalid LZW code size.");
  const int clear = 1 << minCodeSize, end = clear + 1;
  std::array<std::uint16_t, 4096> prefix{};
  std::array<std::uint8_t, 4096> suffix{}, first{};
  std::array<std::uint8_t, 4097> stack{};
  for (int i = 0; i < clear; ++i) { suffix[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i); first[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i); }
  int size = minCodeSize + 1, next = clear + 2, old = -1;
  std::uint32_t bits = 0;
  int count = 0;
  std::size_t at = 0;
  out.assign(pixels, 0);
  std::size_t written = 0;
  while (written < pixels) {
    while (count < size && at < data.size()) { bits |= std::uint32_t(data[at++]) << count; count += 8; }
    if (count < size) break;  // the data ended early: the rest stays index 0, as browsers show it
    const int code = static_cast<int>(bits & ((1u << size) - 1));
    bits >>= size;
    count -= size;
    if (code == clear) { size = minCodeSize + 1; next = clear + 2; old = -1; continue; }
    if (code == end) break;
    int depth = 0, walk = code;
    std::uint8_t head;
    if (old < 0) {
      if (code >= clear) throw DecodeError("The GIF frame data is damaged.");
      out[written++] = static_cast<std::uint8_t>(code);
      old = code;
      continue;
    }
    if (code < next) {
      head = first[static_cast<std::size_t>(code)];
    } else if (code == next) {
      head = first[static_cast<std::size_t>(old)];
      stack[static_cast<std::size_t>(depth++)] = head;  // KwKwK: old's string plus its own first byte
      walk = old;
    } else {
      throw DecodeError("The GIF frame data is damaged.");
    }
    while (walk >= clear) { stack[static_cast<std::size_t>(depth++)] = suffix[static_cast<std::size_t>(walk)]; walk = prefix[static_cast<std::size_t>(walk)]; }
    stack[static_cast<std::size_t>(depth++)] = static_cast<std::uint8_t>(walk);
    while (depth && written < pixels) out[written++] = stack[static_cast<std::size_t>(--depth)];
    if (next < 4096) {
      prefix[static_cast<std::size_t>(next)] = static_cast<std::uint16_t>(old);
      suffix[static_cast<std::size_t>(next)] = head;
      first[static_cast<std::size_t>(next)] = first[static_cast<std::size_t>(old)];
      next++;
      if (next == (1 << size) && size < 12) size++;
    }
    old = code;
  }
}
}  // namespace

bool isGifAsset(const std::string& path, const std::string& name, const std::string& url) {
  if (endsWithGif(path) || endsWithGif(name) || endsWithGif(url)) return true;
  std::string lower = url.substr(0, 15);
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return lower.rfind("data:image/gif;", 0) == 0 || lower.rfind("data:image/gif,", 0) == 0;
}

std::unique_ptr<GifAnimation> GifAnimation::open(const std::string& path) { return fromBytes(readFile(path)); }

std::unique_ptr<GifAnimation> GifAnimation::fromBytes(std::vector<std::uint8_t> bytes) {
  std::unique_ptr<GifAnimation> gif(new GifAnimation());
  gif->parse(bytes);
  const std::size_t frameBytes = static_cast<std::size_t>(gif->width_) * gif->height_ * 4;
  gif->cacheLimit_ = std::max<std::size_t>(1, std::min<std::size_t>(6, (32u << 20) / std::max<std::size_t>(1, frameBytes)));
  // _hasTransparency() on the first frame, as LiveEngine checks the element.
  const auto& first = gif->frame(0);
  bool transparentPixel = false;
  for (std::size_t i = 3; i < first.size(); i += 4) if (first[i] < 255) { transparentPixel = true; break; }
  gif->hasAlpha_ = (gif->frames_.size() >= 2 && gif->hasAlpha_) || transparentPixel;
  return gif;
}

// gifMetadata() plus the pixel data: unequal delays (sub-20 ms delays and
// unspecified ones count as 100 ms, like Chromium), disposal and transparency.
void GifAnimation::parse(const std::vector<std::uint8_t>& bytes) {
  if (bytes.size() < 13 || (std::string(bytes.begin(), bytes.begin() + 6) != "GIF87a" && std::string(bytes.begin(), bytes.begin() + 6) != "GIF89a")) throw DecodeError("The file is not a GIF.");
  width_ = bytes[6] | (bytes[7] << 8);
  height_ = bytes[8] | (bytes[9] << 8);
  if (!width_ || !height_ || width_ > 16384 || height_ > 16384) throw DecodeError("Images must be 1 to 16384 pixels per side.");
  std::size_t offset = 13;
  auto require = [&](std::size_t count) { if (offset + count > bytes.size()) throw DecodeError("The GIF data is incomplete."); };
  if (bytes[10] & 128) {
    const std::size_t size = 3 * (std::size_t(1) << ((bytes[10] & 7) + 1));
    require(size);
    globalPalette_.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset), bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
    offset += size;
  }
  auto blocks = [&](std::vector<std::uint8_t>* into) {
    while (true) {
      require(1);
      const std::size_t size = bytes[offset++];
      if (!size) return;
      require(size);
      if (into) into->insert(into->end(), bytes.begin() + static_cast<std::ptrdiff_t>(offset), bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
      offset += size;
    }
  };
  double delay = 0.1;
  Frame control;  // the graphic control extension for the next image
  bool anyTransparent = false;
  while (offset < bytes.size()) {
    const std::uint8_t marker = bytes[offset++];
    if (marker == 0x3b) break;
    if (marker == 0x21) {
      require(1);
      if (bytes[offset++] == 0xf9) {
        require(6);
        if (bytes[offset] != 4 || bytes[offset + 5] != 0) throw DecodeError("Invalid GIF frame control.");
        const int hundredths = bytes[offset + 2] | (bytes[offset + 3] << 8);
        delay = hundredths < 2 ? 0.1 : hundredths / 100.0;
        control.transparent = bytes[offset + 1] & 1;
        control.disposal = static_cast<std::uint8_t>((bytes[offset + 1] >> 2) & 7);
        control.transparentIndex = bytes[offset + 4];
        anyTransparent = anyTransparent || control.transparent;
        offset += 6;
      } else {
        blocks(nullptr);
      }
    } else if (marker == 0x2c) {
      require(9);
      Frame frame = control;
      frame.left = bytes[offset] | (bytes[offset + 1] << 8);
      frame.top = bytes[offset + 2] | (bytes[offset + 3] << 8);
      frame.width = bytes[offset + 4] | (bytes[offset + 5] << 8);
      frame.height = bytes[offset + 6] | (bytes[offset + 7] << 8);
      const std::uint8_t packed = bytes[offset + 8];
      frame.interlaced = packed & 64;
      offset += 9;
      if (packed & 128) {
        const std::size_t size = 3 * (std::size_t(1) << ((packed & 7) + 1));
        require(size);
        frame.palette.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset), bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
        offset += size;
      }
      require(1);
      frame.minCodeSize = bytes[offset++];
      blocks(&frame.data);
      duration_ += delay;
      ends_.push_back(duration_);
      delay = 0.1;
      control = Frame{};
      frames_.push_back(std::move(frame));
    } else {
      throw DecodeError("Invalid GIF image block.");
    }
  }
  if (frames_.empty()) throw DecodeError("The GIF has no frames.");
  hasAlpha_ = anyTransparent;
}

std::size_t GifAnimation::indexAt(double time) const {
  const double target = std::max(0.0, std::min(duration_ - 0.000001, std::isfinite(time) ? time : 0.0));
  const auto found = static_cast<std::size_t>(std::upper_bound(ends_.begin(), ends_.end(), target) - ends_.begin());
  return std::min(found, ends_.size() - 1);
}

void GifAnimation::draw(const Frame& frame) {
  const std::vector<std::uint8_t>& palette = frame.palette.empty() ? globalPalette_ : frame.palette;
  const std::size_t pixels = static_cast<std::size_t>(frame.width) * frame.height;
  std::vector<std::uint8_t> indices;
  decodeLzw(frame.data, frame.minCodeSize, indices, pixels);
  // Interlaced rows arrive in four passes: every 8th row from 0, every 8th
  // from 4, every 4th from 2, every 2nd from 1.
  std::vector<std::uint32_t> rows(frame.height);
  if (frame.interlaced) {
    std::uint32_t row = 0;
    for (const auto& [start, step] : {std::pair{0u, 8u}, std::pair{4u, 8u}, std::pair{2u, 4u}, std::pair{1u, 2u}})
      for (std::uint32_t y = start; y < frame.height; y += step) rows[row++] = y;
  } else {
    for (std::uint32_t y = 0; y < frame.height; ++y) rows[y] = y;
  }
  for (std::uint32_t r = 0; r < frame.height; ++r) {
    const std::uint32_t y = frame.top + rows[r];
    if (y >= height_) continue;
    for (std::uint32_t x = 0; x < frame.width; ++x) {
      const std::uint32_t cx = frame.left + x;
      if (cx >= width_) continue;
      const std::uint8_t index = indices[static_cast<std::size_t>(r) * frame.width + x];
      if (frame.transparent && index == frame.transparentIndex) continue;
      std::uint8_t* pixel = canvas_.data() + (static_cast<std::size_t>(y) * width_ + cx) * 4;
      const std::size_t at = static_cast<std::size_t>(index) * 3;
      if (at + 2 < palette.size()) { pixel[0] = palette[at]; pixel[1] = palette[at + 1]; pixel[2] = palette[at + 2]; }
      else { pixel[0] = pixel[1] = pixel[2] = 0; }
      pixel[3] = 255;
    }
  }
}

const std::vector<std::uint8_t>& GifAnimation::frame(std::size_t index) {
  index = std::min(index, frames_.size() - 1);
  for (auto item = cache_.begin(); item != cache_.end(); ++item)
    if (item->first == index) { cache_.splice(cache_.begin(), cache_, item); return cache_.front().second; }
  const std::size_t bytes = static_cast<std::size_t>(width_) * height_ * 4;
  if (composed_ < 0 || static_cast<std::size_t>(composed_) > index) { canvas_.assign(bytes, 0); composed_ = -1; }
  while (composed_ < static_cast<std::int64_t>(index)) {
    if (composed_ >= 0) {
      // Dispose of the frame on the canvas before drawing the next one.
      const Frame& shown = frames_[static_cast<std::size_t>(composed_)];
      if (shown.disposal == 2) {
        for (std::uint32_t y = shown.top; y < std::min(height_, shown.top + shown.height); ++y)
          for (std::uint32_t x = shown.left; x < std::min(width_, shown.left + shown.width); ++x)
            std::fill_n(canvas_.data() + (static_cast<std::size_t>(y) * width_ + x) * 4, 4, std::uint8_t(0));
      } else if (shown.disposal == 3 && previous_.size() == bytes) {
        canvas_ = previous_;
      }
    }
    const Frame& next = frames_[static_cast<std::size_t>(composed_ + 1)];
    if (next.disposal == 3) previous_ = canvas_;
    draw(next);
    composed_++;
  }
  cache_.emplace_front(index, canvas_);
  while (cache_.size() > cacheLimit_) cache_.pop_back();
  return cache_.front().second;
}

std::vector<std::size_t> GifAnimation::cachedFrames() const {
  std::vector<std::size_t> out;
  for (const auto& [index, pixels] : cache_) { (void)pixels; out.push_back(index); }
  return out;
}

}  // namespace prism::media
