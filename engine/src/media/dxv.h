// Resolume DXV frames to DXT/BC blocks (port of reference/gpu-video/dxv.js, after
// FFmpeg's dxv.c; LGPL-2.1-or-later, see dxv.cpp).
#pragma once

#include <string>
#include <vector>

#include "media/hap.h"

namespace prism::media {

bool isDxvFourcc(const std::string& fourcc);
// The texture format a frame declares (DXT1, DXT5, YCG6, YG10), or "".
std::string dxvFormat(const std::vector<std::uint8_t>& bytes);
bool dxvHasAlpha(const std::string& format);
VideoFrame decodeDxvFrame(const std::vector<std::uint8_t>& bytes, std::uint32_t width, std::uint32_t height);

}  // namespace prism::media
