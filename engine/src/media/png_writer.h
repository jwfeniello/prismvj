// PNG encoding for snapshots (docs/cpp-port-plan.md, milestone 1F). Windows
// encodes through WIC; elsewhere a portable writer stores the image with
// uncompressed deflate blocks (valid PNG, larger files) until FFmpeg's or
// another codec library arrives.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace prism::media {

// rgba: straight alpha, row 0 at the top. Throws std::runtime_error.
std::vector<std::uint8_t> encodePng(std::uint32_t width, std::uint32_t height, const std::vector<std::uint8_t>& rgba);
// Writes next to the destination, then renames over it.
void writeFileAtomic(const std::string& path, const std::vector<std::uint8_t>& bytes);

}  // namespace prism::media
