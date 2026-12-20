// Pictures back from the GPU without waiting for it (Device::readPixels costs
// the render loop 7-15 ms at 1080p): push() starts a copy that arrives a frame
// or two later. Uses the render thread's context.
//
// A steady stream (recording, the ring monitor, NDI) gives a `Use`: pump() maps
// what has arrived and a worker reads it there. Reading 8 MB takes 1-2 ms, but
// 5-16 ms while decoders fill the memory bus, so the render thread does not.
// A single picture is fetched with pop().
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "gpu/device.h"

namespace prism::gpu {

class Readback {
 public:
  struct Picture {
    std::vector<std::uint8_t> pixels;  // pop(): RGBA8, as readPixels gives them
    std::uint32_t width = 0, height = 0;
    double time = 0;
    std::int64_t index = 0;
    // The rows packed into `buffer` (used again when it is large enough).
    static std::vector<std::uint8_t> packed(const std::uint8_t* rows, std::size_t pitch, std::uint32_t width, std::uint32_t height, std::vector<std::uint8_t> buffer = {});
  };
  // Runs on the worker, one picture at a time in the order of push(). The rows
  // are `pitch` bytes apart and valid until it returns; `about` has no pixels.
  using Use = std::function<void(const std::uint8_t* rows, std::size_t pitch, const Picture& about)>;

  explicit Readback(Device& device, std::size_t slots = 4, Use use = {});
  ~Readback();  // after the picture in use; what has not arrived is dropped
  Readback(const Readback&) = delete;
  Readback& operator=(const Readback&) = delete;

  // Creates the slots for pictures of this size now. On any thread, before use.
  void reserve(std::uint32_t width, std::uint32_t height);
  // False when every slot is still on its way or in use.
  bool push(const Texture& texture, double time, std::int64_t index = 0);
  // With a Use: hands over what has arrived and takes back what has been read.
  enum class Wait { None, OneSlot, All };  // OneSlot: until push() has room
  void pump(Wait wait = Wait::None);
  bool empty() const;  // nothing on its way or in use
  // Without one: the oldest picture, if it has arrived.
  std::optional<Picture> pop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prism::gpu
