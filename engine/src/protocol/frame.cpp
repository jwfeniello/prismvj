#include "protocol/frame.h"

#include <stdexcept>

namespace prism::protocol {

namespace {
std::uint32_t read32(const std::uint8_t* p) {
  return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
}
std::uint16_t read16(const std::uint8_t* p) { return std::uint16_t(p[0] | p[1] << 8); }
}  // namespace

std::vector<std::uint8_t> encode(std::uint16_t type, std::string_view body) {
  if (body.size() > kMaxBody) throw std::length_error("message body exceeds 16 MiB");
  const auto length = static_cast<std::uint32_t>(body.size());
  std::vector<std::uint8_t> out;
  out.reserve(kHeaderSize + body.size());
  for (int shift = 0; shift < 32; shift += 8) out.push_back(std::uint8_t(length >> shift));
  out.push_back(std::uint8_t(type));
  out.push_back(std::uint8_t(type >> 8));
  out.push_back(0);
  out.push_back(0);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

void FrameReader::feed(const std::uint8_t* data, std::size_t size) {
  // Drop consumed bytes before growing, so a long session does not keep them.
  if (offset_ > 0 && offset_ * 2 >= buffer_.size()) {
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(offset_));
    offset_ = 0;
  }
  buffer_.insert(buffer_.end(), data, data + size);
}

std::optional<Message> FrameReader::next() {
  if (buffered() < kHeaderSize) return std::nullopt;
  const std::uint8_t* header = buffer_.data() + offset_;
  const std::uint32_t length = read32(header);
  if (length > kMaxBody) throw std::runtime_error("message body exceeds 16 MiB");
  if (header[6] != 0 || header[7] != 0) throw std::runtime_error("reserved header bytes are not zero");
  if (buffered() < kHeaderSize + length) return std::nullopt;
  Message message;
  message.type = read16(header + 4);
  message.body.assign(reinterpret_cast<const char*>(header + kHeaderSize), length);
  offset_ += kHeaderSize + length;
  return message;
}

}  // namespace prism::protocol
