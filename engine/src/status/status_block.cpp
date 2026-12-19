#include "status/status_block.h"

#include <algorithm>
#include <cstring>

namespace prism::status {

namespace {
template <typename T>
void put(std::uint8_t* block, std::size_t at, T value) {
  std::memcpy(block + at, &value, sizeof value);
}
}  // namespace

StatusWriter::StatusWriter(const std::string& name) : memory_(platform::SharedMemory::create(name, kBlockSize)) {
  std::uint8_t* block = memory_.data();
  std::memset(block, 0, kBlockSize);
  put(block, offset::magic, kMagic);
  put(block, offset::version, kLayoutVersion);
  put(block, offset::tailOffset, static_cast<std::uint32_t>(offset::arrays));
  put(block, offset::tailLength, std::uint32_t{2});
  std::memcpy(block + offset::arrays, "{}", 2);
}

void StatusWriter::write(const Frame& frame) {
  std::uint8_t* block = memory_.data();
  auto sequence = status::sequence(block);
  const std::uint64_t start = sequence.load(std::memory_order_relaxed);
  sequence.store(start + 1, std::memory_order_relaxed);  // odd: writing
  std::atomic_thread_fence(std::memory_order_release);

  put(block, offset::time, frame.time);
  put(block, offset::frame, frame.frame);
  put(block, offset::fps, frame.fps);
  put(block, offset::cpuMs, frame.cpuMs);
  put(block, offset::gpuMs, frame.gpuMs);
  put(block, offset::revision, frame.revision);
  put(block, offset::missed, frame.missedPresents);
  put(block, offset::voices, frame.voices);
  const std::size_t meters = std::min(frame.meters.size(), kMaxMeters), spectra = std::min(frame.spectra.size(), kMaxSpectra);
  put(block, offset::meters, static_cast<std::uint32_t>(meters));
  put(block, offset::spectra, static_cast<std::uint32_t>(spectra));
  for (std::size_t i = 0; i < meters; ++i) std::memcpy(block + meterAt(i), frame.meters[i].data(), sizeof frame.meters[i]);
  for (std::size_t i = 0; i < spectra; ++i) std::memcpy(block + spectrumAt(meters, i), frame.spectra[i].data(), sizeof frame.spectra[i]);
  const std::size_t tailAt = spectrumAt(meters, spectra);
  static constexpr char overflow[] = "{\"error\":\"status tail too long\"}";
  const bool fits = frame.tail.size() <= kBlockSize - tailAt;
  const char* tail = fits ? frame.tail.data() : overflow;
  const auto length = static_cast<std::uint32_t>(fits ? frame.tail.size() : sizeof overflow - 1);
  put(block, offset::tailOffset, static_cast<std::uint32_t>(tailAt));
  put(block, offset::tailLength, length);
  std::memcpy(block + tailAt, tail, length);

  sequence.store(start + 2, std::memory_order_release);  // even: complete
}

}  // namespace prism::status
