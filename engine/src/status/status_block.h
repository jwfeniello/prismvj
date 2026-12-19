// Engine side of the status block: rewritten after every engine frame under a
// seqlock so readers in other processes never see a half-written frame.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "platform/shared_memory.h"
#include "status/status_layout.h"

namespace prism::status {

struct Frame {
  double time = 0;
  std::uint64_t frame = 0;
  float fps = 0, cpuMs = 0, gpuMs = 0, revision = 0;
  std::uint32_t missedPresents = 0, voices = 0;
  std::vector<std::array<float, kMeterFloats>> meters;
  std::vector<std::array<float, kSpectrumFloats>> spectra;
  std::string tail = "{}";  // JSON: ids for hashed entries and rare values
};

class StatusWriter {
 public:
  // Creates the region `name` (from --status).
  explicit StatusWriter(const std::string& name);
  // Writes `frame`; a tail too long for the block is replaced by an error object.
  void write(const Frame& frame);

 private:
  platform::SharedMemory memory_;
};

}  // namespace prism::status
