// Standard base64 (RFC 4648, with padding) for pixel payloads in test-mode
// replies and requests.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace prism::protocol {

std::string base64Encode(const std::uint8_t* data, std::size_t size);
// Throws std::runtime_error on characters outside the alphabet or bad padding.
std::vector<std::uint8_t> base64Decode(std::string_view text);

}  // namespace prism::protocol
