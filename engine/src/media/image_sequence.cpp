#include "media/image_sequence.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <regex>
#include <system_error>

namespace prism::media {

namespace {
constexpr std::uint32_t kMaxFrames = 100000;
constexpr std::array<const char*, 9> kExtensions{"png", "jpg", "jpeg", "tif", "tiff", "tga", "bmp", "webp", "exr"};

std::filesystem::path fromUtf8(const std::string& text) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}
std::string toUtf8(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}
std::string padded(std::uint64_t number, std::uint32_t width) {
  std::string digits = std::to_string(number);
  if (digits.size() < width) digits.insert(0, width - digits.size(), '0');
  return digits;
}
bool isFile(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::is_regular_file(path, error);
}
}  // namespace

std::string ImageSequence::framePath(std::uint32_t index) const {
  return toUtf8(fromUtf8(directory) / fromUtf8(prefix + padded(start + index, padding) + suffix));
}

std::optional<ImageSequence> findImageSequence(const std::string& frame) {
  const std::filesystem::path path = fromUtf8(frame);
  const std::string name = toUtf8(path.filename());
  static const std::regex pattern(R"(^(.*?)(\d{1,15})(\.[A-Za-z0-9]{1,8})$)");
  std::smatch match;
  if (!std::regex_match(name, match, pattern)) return std::nullopt;
  std::string extension = match[3].str().substr(1);
  std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (std::find(kExtensions.begin(), kExtensions.end(), extension) == kExtensions.end()) return std::nullopt;
  const std::string digits = match[2].str();
  const std::uint64_t number = std::stoull(digits);
  // A digit string fits padding width w when padStart(w, '0') reproduces it;
  // an unpadded name may also belong to the unpadded run. The longest run wins,
  // the wider padding on a tie (findImageSequence).
  std::vector<std::uint32_t> widths{static_cast<std::uint32_t>(digits.size())};
  if (digits.size() > 1 && digits[0] != '0') widths.push_back(1);
  std::optional<ImageSequence> best;
  for (std::uint32_t width : widths) {
    if (padded(number, width) != digits) continue;
    ImageSequence sequence{toUtf8(path.parent_path()), match[1].str(), match[3].str(), width, number, 1};
    auto at = [&](std::uint64_t n) { return fromUtf8(sequence.directory) / fromUtf8(sequence.prefix + padded(n, width) + sequence.suffix); };
    while (sequence.start > 0 && sequence.count < kMaxFrames && isFile(at(sequence.start - 1))) {
      sequence.start--;
      sequence.count++;
    }
    while (sequence.count < kMaxFrames && isFile(at(sequence.start + sequence.count))) sequence.count++;
    if (sequence.count < 2) continue;
    if (!best || sequence.count > best->count) best = sequence;
  }
  return best;
}

}  // namespace prism::media
