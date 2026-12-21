// Art-Net 4 and sACN (ANSI E1.31) framing (docs/cpp-port-plan.md, milestone
// 1F): a port of the codec half of reference/node/dmx-network.cjs. Encoders throw
// std::out_of_range (RangeError) or std::domain_error (TypeError) on invalid
// arguments; decoders never throw and return nothing for malformed packets.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace prism::output {

using Bytes = std::vector<std::uint8_t>;
constexpr int kArtnetPort = 6454, kE131Port = 5568;
constexpr int kOpPoll = 0x2000, kOpPollReply = 0x2100, kOpDmx = 0x5000, kArtnetVersion = 14;
constexpr int kE131Preview = 0x80, kE131Terminated = 0x40, kE131ForceSync = 0x20;

int portAddress(double net, double subnet, double universe);

Bytes encodeArtDmx(double universe, double sequence, double physical, const Bytes& data);
Bytes encodeArtPoll(double flags, double diagPriority);
struct PollReplyPort {
  std::string direction;  // "input" or "output"
  double universe = 0;
};
struct PollReply {
  std::string ip = "0.0.0.0";
  double port = kArtnetPort, version = 1;
  std::string shortName = "PrismVJ", longName = "PrismVJ", nodeReport;
  double oem = 0xffff, estaMan = 0;
  std::vector<PollReplyPort> ports;
  std::optional<std::array<std::uint8_t, 6>> mac;
  double bindIndex = 0, style = 0;
};
Bytes encodeArtPollReply(const PollReply& reply);

struct ArtNetPacket {
  int opcode = 0;
  // ArtDmx
  int universe = 0, sequence = 0, physical = 0;
  Bytes data;
  // ArtPoll
  int flags = 0, diagPriority = 0;
  // ArtPollReply
  std::string ip, shortName, longName, nodeReport, mac;
  int port = 0, version = 0, netSwitch = 0, subSwitch = 0, oem = 0, status1 = 0, estaMan = 0, style = 0, bindIndex = 0;
  std::vector<std::pair<std::string, int>> ports;  // direction, universe
};
std::optional<ArtNetPacket> decodeArtNet(const std::uint8_t* data, std::size_t length);

std::string e131MulticastAddress(double universe);
struct E131 {
  double universe = 0, sequence = 0, priority = 100, options = 0, syncAddress = 0, startCode = 0;
  std::string sourceName = "PrismVJ";
  Bytes cid;  // 16 bytes
  Bytes data;
};
Bytes encodeE131(const E131& packet);
struct E131Packet {
  int universe = 0, sequence = 0, priority = 0, syncAddress = 0, options = 0, startCode = 0;
  bool preview = false, terminated = false;
  std::string sourceName;
  Bytes cid, data;
};
std::optional<E131Packet> decodeE131(const std::uint8_t* data, std::size_t length);

}  // namespace prism::output
