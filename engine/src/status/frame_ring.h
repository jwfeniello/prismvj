// Engine side of the CPU frame ring: the monitor fallback and the carrier for
// test-mode pixel replies (frame_ring_layout.h).
#pragma once

#include <cstdint>
#include <string>

#include "platform/shared_memory.h"
#include "status/frame_ring_layout.h"

namespace prism::ring {

class FrameRing {
 public:
  // Creates the region `name` (from --frames) for frames up to `maxPixels`.
  FrameRing(const std::string& name, std::size_t maxPixels);

  // Writes a frame into the slot after the newest one. Returns the slot, or
  // -1 if the frame is larger than a slot. `pitch`: bytes from row to row, 0 when packed.
  int write(const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height, double stamp, std::uint64_t frame, std::size_t pitch = 0);

  std::size_t maxPixels() const { return maxPixels_; }
  std::uint8_t* region() const { return memory_.data(); }

 private:
  platform::SharedMemory memory_;
  std::size_t maxPixels_;
  std::uint32_t slotBytes_;
  std::uint32_t next_ = 0;
};

}  // namespace prism::ring
