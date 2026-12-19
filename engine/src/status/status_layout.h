// Status block layout and the seqlock read (docs/engine-protocol.md, "Status
// block"). Header-only so the N-API client (native/engine-client) shares it.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace prism::status {

inline constexpr std::uint32_t kMagic = 0x4d535250;  // "PRSM" little-endian
inline constexpr std::uint32_t kLayoutVersion = 0;
inline constexpr std::size_t kBlockSize = 64 * 1024;

namespace offset {
inline constexpr std::size_t magic = 0, version = 4, sequence = 8, time = 16, frame = 24;
inline constexpr std::size_t fps = 32, cpuMs = 36, gpuMs = 40, revision = 44;
inline constexpr std::size_t missed = 48, voices = 52, meters = 56, spectra = 60;
inline constexpr std::size_t tailOffset = 64, tailLength = 68;
inline constexpr std::size_t arrays = 72;
}  // namespace offset

// The arrays: voices (none yet), then meters (peak L, peak R, RMS L, RMS R),
// then spectra (64 bands, 0..1), all f32. The tail's "meters" and "spectra"
// name their entries in order.
inline constexpr std::size_t kMeterFloats = 4, kSpectrumFloats = 64;
inline constexpr std::size_t kMaxMeters = 512, kMaxSpectra = 64;
inline constexpr std::size_t meterAt(std::size_t index) { return offset::arrays + index * kMeterFloats * sizeof(float); }
inline constexpr std::size_t spectrumAt(std::size_t meters, std::size_t index) { return meterAt(meters) + index * kSpectrumFloats * sizeof(float); }

inline std::atomic_ref<std::uint64_t> sequence(std::uint8_t* block) {
  return std::atomic_ref<std::uint64_t>(*reinterpret_cast<std::uint64_t*>(block + offset::sequence));
}

// Copies a consistent snapshot of `block` into `out` (kBlockSize bytes).
// Returns false if the writer kept the block busy for every attempt.
inline bool readConsistent(const std::uint8_t* block, std::uint8_t* out, int attempts = 64) {
  auto* mutableBlock = const_cast<std::uint8_t*>(block);  // atomic_ref needs non-const; only loads are done
  for (int i = 0; i < attempts; ++i) {
    const std::uint64_t before = sequence(mutableBlock).load(std::memory_order_acquire);
    if (before & 1u) continue;
    std::memcpy(out, block, kBlockSize);
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t after = sequence(mutableBlock).load(std::memory_order_relaxed);
    if (before == after) return true;
  }
  return false;
}

template <typename T>
T get(const std::uint8_t* block, std::size_t at) {
  T value;
  std::memcpy(&value, block + at, sizeof value);
  return value;
}

}  // namespace prism::status
