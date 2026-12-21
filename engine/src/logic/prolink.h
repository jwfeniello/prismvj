// Pro DJ Link packets (docs/cpp-port-plan.md, milestone 2B): ports of the
// packet half of reference/node/prolink.cjs. UDP announce/beat/position/status
// parsing, our announce packet, the database server's message encoding and
// decoding, the track fields of a metadata menu and the interface choice. The
// network client (sockets, timers, lookups) comes with the engine's clock
// sources.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "protocol/json.h"

namespace prism::logic {

using Bytes = std::vector<std::uint8_t>;

json::Value parseAnnounce(const std::uint8_t* data, std::size_t length);  // or null
json::Value parseBeat(const std::uint8_t* data, std::size_t length);
json::Value parseStatus(const std::uint8_t* data, std::size_t length);
Bytes makeAnnounce(int number, const std::string& name, const std::vector<int>& mac, const std::string& ip);
// interfaces: Object.entries(os.networkInterfaces()): [[name, [{ address, netmask, family, internal, mac }]]...].
json::Value interfaceFor(const json::Value* address, const json::Value& interfaces);
// message(transaction, type, args): a database request of u32 arguments.
Bytes dbMessage(std::uint32_t transaction, std::uint32_t type, const std::vector<std::uint32_t>& args);
// One message from a database byte stream: { transaction, type, args } and the
// bytes it used; nothing when the stream is incomplete; throws std::runtime_error
// on bad data (as Reader.message() rejects).
struct Decoded {
  json::Value message;
  std::size_t consumed = 0;
};
std::optional<Decoded> decodeDbMessage(const std::uint8_t* data, std::size_t length);
// The track fields of metadata menu items (queryTrack), for one track id.
json::Value trackFromItems(double trackId, const json::Value& items);

}  // namespace prism::logic
