// The OSC packet codec of reference/node/osc.cjs (docs/cpp-port-plan.md, milestone
// 2C): types i, f, s, T, F, N; immediate bundles up to four deep and 64
// messages. Malformed padding, non-finite floats, unsupported types and
// scheduled bundles throw std::runtime_error with the JavaScript messages.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "protocol/json.h"

namespace prism::logic {

// [{ address, args: [number | string | bool | null] }]
json::Value parseOSC(const std::uint8_t* data, std::size_t length);
// address: string; args: array of up to 16 finite numbers, strings and booleans.
std::vector<std::uint8_t> encodeOSC(const json::Value& address, const json::Value& args);

}  // namespace prism::logic
