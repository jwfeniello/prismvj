#include "status/frame_ring.h"

#include <stdexcept>

namespace prism::ring {

namespace {
template <typename T>
void put(std::uint8_t* base, std::size_t at, T value) {
  std::memcpy(base + at, &value, sizeof value);
}
}  // namespace

FrameRing::FrameRing(const std::string& name, std::size_t maxPixels)
    : memory_(platform::SharedMemory::create(name, regionSize(maxPixels))), maxPixels_(maxPixels) {
  const std::size_t slotBytes = kSlotHeader + maxPixels * 4;
  if (slotBytes > 0xffffffffu) throw std::runtime_error("Frame ring slots are limited to 4 GiB.");
  slotBytes_ = static_cast<std::uint32_t>(slotBytes);
  std::uint8_t* region = memory_.data();
  std::memset(region, 0, kHeader);
  put(region, offset::magic, kMagic);
  put(region, offset::version, kLayoutVersion);
  put(region, offset::slots, kSlots);
  put(region, offset::slotBytes, slotBytes_);
  for (std::uint32_t i = 0; i < kSlots; ++i) std::memset(slotAt(region, slotBytes_, i), 0, kSlotHeader);
}

int FrameRing::write(const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height, double stamp, std::uint64_t frame, std::size_t pitch) {
  const std::size_t bytes = static_cast<std::size_t>(width) * height * 4;
  if (bytes > maxPixels_ * 4) return -1;
  const std::uint32_t index = next_;
  next_ = (next_ + 1) % kSlots;
  std::uint8_t* slot = slotAt(memory_.data(), slotBytes_, index);
  auto seq = sequence(slot);
  const std::uint64_t start = seq.load(std::memory_order_relaxed);
  seq.store(start + 1, std::memory_order_relaxed);  // odd: writing
  std::atomic_thread_fence(std::memory_order_release);
  put(slot, offset::width, width);
  put(slot, offset::height, height);
  put(slot, offset::stamp, stamp);
  put(slot, offset::frame, frame);
  const std::size_t row = static_cast<std::size_t>(width) * 4;
  if (!pitch || pitch == row) std::memcpy(slot + kSlotHeader, pixels, bytes);
  else for (std::uint32_t y = 0; y < height; ++y) std::memcpy(slot + kSlotHeader + y * row, pixels + y * pitch, row);
  seq.store(start + 2, std::memory_order_release);  // even: complete
  return static_cast<int>(index);
}

}  // namespace prism::ring
