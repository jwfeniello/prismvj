// Message framing for the control pipe (docs/engine-protocol.md, "Framing"):
// 4-byte little-endian body length, 2-byte little-endian type, 2 reserved
// bytes, then a UTF-8 JSON body.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace prism::protocol {

inline constexpr std::uint32_t kProtocolVersion = 0;
inline constexpr std::size_t kHeaderSize = 8;
inline constexpr std::uint32_t kMaxBody = 16u * 1024u * 1024u;

// Command types (UI to engine).
enum class Command : std::uint16_t {
  Hello = 1,
  ProjectLoad = 2,
  ProjectPatch = 3,
  FxDefine = 4,
  FxRemove = 5,
  TransportFrame = 6,
  TestRender = 100,
  TestReadPixels = 101,
  TestRenderComponent = 102,
  TestRenderAudio = 103,
  TestDeviceLoss = 104,
  TestDeviceRestore = 105,
  TestGpuError = 106,
};

// Event types (engine to UI).
enum class Event : std::uint16_t {
  Hello = 1,
  Reply = 2,
  MediaReady = 3,
  MediaError = 4,
  Error = 5,
  DisplaysChanged = 6,
  ShareSources = 7,
  OutputClosed = 8,
  ProjectResync = 9,
};

struct Message {
  std::uint16_t type = 0;
  std::string body;
};

// Encodes one message. Throws std::length_error if the body exceeds kMaxBody.
std::vector<std::uint8_t> encode(std::uint16_t type, std::string_view body);

// Incremental decoder: feed bytes as they arrive, take whole messages out.
class FrameReader {
 public:
  void feed(const std::uint8_t* data, std::size_t size);
  // The next complete message, if any. Throws std::runtime_error on a
  // malformed header (oversized body or nonzero reserved bytes); the stream
  // cannot be resynchronized after that and the connection must close.
  std::optional<Message> next();
  std::size_t buffered() const { return buffer_.size() - offset_; }

 private:
  std::vector<std::uint8_t> buffer_;
  std::size_t offset_ = 0;
};

}  // namespace prism::protocol
