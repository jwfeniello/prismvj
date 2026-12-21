// Numbered image sequences read in place (docs/cpp-port-plan.md, milestone
// 1D). The Electron app finds a sequence with reference/node/image-sequence.cjs and
// stores its first frame's path and frame rate on a video clip; the engine
// rebuilds the frame names from that path instead of playing a converted copy.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace prism::media {

struct ImageSequence {
  std::string directory, prefix, suffix;  // frame = directory / prefix + number + suffix
  std::uint32_t padding = 1;              // digits, zero padded (1 = unpadded %d)
  std::uint64_t start = 0;
  std::uint32_t count = 0;
  std::string framePath(std::uint32_t index) const;
};

// The consecutive run of existing frames that contains `frame` (parseFrameName
// and runContaining in image-sequence.cjs), or nothing when the name has no
// frame number, the extension is not an image, or fewer than two frames exist.
// At most 100000 frames.
std::optional<ImageSequence> findImageSequence(const std::string& frame);

}  // namespace prism::media
