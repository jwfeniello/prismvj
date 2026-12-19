// CPU frame ring layout (docs/engine-protocol.md, "Monitor frames", the
// fallback when shared textures are unavailable): a header and four slots,
// each with its own seqlock. Header-only so native/engine-client shares it.
//
//   header (64 bytes): magic "PRSF", layout version, slot count, slot bytes
//   slot:   32-byte header (sequence u64, width u32, height u32, stamp f64,
//           frame u64) followed by width * height RGBA8 pixels, premultiplied,
//           row 0 first (the bottom row, as readPixels returns it)
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace prism::ring {

inline constexpr std::uint32_t kMagic = 0x46535250;  // "PRSF"
inline constexpr std::uint32_t kLayoutVersion = 0;
inline constexpr std::uint32_t kSlots = 4;
inline constexpr std::size_t kHeader = 64, kSlotHeader = 32;

namespace offset {
inline constexpr std::size_t magic = 0, version = 4, slots = 8, slotBytes = 12;
// Within a slot:
inline constexpr std::size_t sequence = 0, width = 8, height = 12, stamp = 16, frame = 24;
}  // namespace offset

inline std::size_t regionSize(std::size_t maxPixels) { return kHeader + kSlots * (kSlotHeader + maxPixels * 4); }

inline std::uint8_t* slotAt(std::uint8_t* region, std::uint32_t slotBytes, std::uint32_t index) {
  return region + kHeader + static_cast<std::size_t>(index) * slotBytes;
}

inline std::atomic_ref<std::uint64_t> sequence(std::uint8_t* slot) {
  return std::atomic_ref<std::uint64_t>(*reinterpret_cast<std::uint64_t*>(slot + offset::sequence));
}

template <typename T>
T get(const std::uint8_t* base, std::size_t at) {
  T value;
  std::memcpy(&value, base + at, sizeof value);
  return value;
}

struct Snapshot {
  std::uint32_t width = 0, height = 0;
  double stamp = 0;
  std::uint64_t frame = 0;
  int slot = -1;
};

// Copies the newest complete frame into `out` (at least width * height * 4
// bytes; `capacity` is its size). Returns false if no slot holds a frame.
inline bool readNewest(std::uint8_t* region, std::uint8_t* out, std::size_t capacity, Snapshot& snapshot) {
  const auto slots = get<std::uint32_t>(region, offset::slots);
  const auto slotBytes = get<std::uint32_t>(region, offset::slotBytes);
  for (int attempt = 0; attempt < 16; ++attempt) {
    // Pick the slot with the highest frame number, then copy it consistently.
    int best = -1;
    std::uint64_t bestFrame = 0;
    for (std::uint32_t i = 0; i < slots && i < kSlots; ++i) {
      std::uint8_t* slot = slotAt(region, slotBytes, i);
      const std::uint64_t before = sequence(slot).load(std::memory_order_acquire);
      if (!before || (before & 1u)) continue;
      const auto frame = get<std::uint64_t>(slot, offset::frame);
      if (best < 0 || frame > bestFrame) { best = static_cast<int>(i); bestFrame = frame; }
    }
    if (best < 0) return false;
    std::uint8_t* slot = slotAt(region, slotBytes, static_cast<std::uint32_t>(best));
    const std::uint64_t before = sequence(slot).load(std::memory_order_acquire);
    if (before & 1u) continue;
    Snapshot copy;
    copy.width = get<std::uint32_t>(slot, offset::width);
    copy.height = get<std::uint32_t>(slot, offset::height);
    copy.stamp = get<double>(slot, offset::stamp);
    copy.frame = get<std::uint64_t>(slot, offset::frame);
    copy.slot = best;
    const std::size_t bytes = static_cast<std::size_t>(copy.width) * copy.height * 4;
    if (bytes > capacity || bytes > slotBytes - kSlotHeader) return false;
    std::memcpy(out, slot + kSlotHeader, bytes);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (sequence(slot).load(std::memory_order_relaxed) != before) continue;
    snapshot = copy;
    return true;
  }
  return false;
}

}  // namespace prism::ring
