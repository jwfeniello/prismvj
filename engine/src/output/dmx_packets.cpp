#include "output/dmx_packets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <regex>
#include <stdexcept>

namespace prism::output {

namespace {
const std::uint8_t kArtnetId[8] = {'A', 'r', 't', '-', 'N', 'e', 't', 0};
const std::uint8_t kAcnId[12] = {0x41, 0x53, 0x43, 0x2d, 0x45, 0x31, 0x2e, 0x31, 0x37, 0x00, 0x00, 0x00};

bool isInt(double value, double min, double max) { return std::isfinite(value) && value == std::floor(value) && value >= min && value <= max; }
void be16(Bytes& p, std::size_t at, unsigned v) { p[at] = static_cast<std::uint8_t>(v >> 8); p[at + 1] = static_cast<std::uint8_t>(v); }
void le16(Bytes& p, std::size_t at, unsigned v) { p[at] = static_cast<std::uint8_t>(v); p[at + 1] = static_cast<std::uint8_t>(v >> 8); }
void be32(Bytes& p, std::size_t at, std::uint32_t v) { be16(p, at, v >> 16); be16(p, at + 2, v & 0xffff); }
unsigned rbe16(const std::uint8_t* b, std::size_t at) { return static_cast<unsigned>(b[at]) << 8 | b[at + 1]; }
unsigned rle16(const std::uint8_t* b, std::size_t at) { return static_cast<unsigned>(b[at + 1]) << 8 | b[at]; }
std::uint32_t rbe32(const std::uint8_t* b, std::size_t at) { return static_cast<std::uint32_t>(rbe16(b, at)) << 16 | rbe16(b, at + 2); }

const Bytes& dmxBytes(const Bytes& data) {
  if (data.size() > 512) throw std::domain_error("DMX data must be a Uint8Array of at most 512 bytes.");
  return data;
}

// UTF-8 text to code points.
std::vector<std::uint32_t> codePoints(const std::string& text) {
  std::vector<std::uint32_t> out;
  for (std::size_t i = 0; i < text.size();) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    std::uint32_t cp = c;
    std::size_t length = 1;
    if (c >= 0xF0 && i + 3 < text.size() + 0) { cp = (c & 7u) << 18 | (text[i + 1] & 0x3Fu) << 12 | (text[i + 2] & 0x3Fu) << 6 | (text[i + 3] & 0x3Fu); length = 4; }
    else if (c >= 0xE0 && i + 2 < text.size()) { cp = (c & 15u) << 12 | (text[i + 1] & 0x3Fu) << 6 | (text[i + 2] & 0x3Fu); length = 3; }
    else if (c >= 0xC0 && i + 1 < text.size()) { cp = (c & 31u) << 6 | (text[i + 1] & 0x3Fu); length = 2; }
    out.push_back(cp);
    i += length;
  }
  return out;
}
void appendUtf8(std::string& out, std::uint32_t cp) {
  if (cp < 0x80) out += static_cast<char>(cp);
  else if (cp < 0x800) { out += static_cast<char>(0xC0 | cp >> 6); out += static_cast<char>(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) { out += static_cast<char>(0xE0 | cp >> 12); out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
  else { out += static_cast<char>(0xF0 | cp >> 18); out += static_cast<char>(0x80 | (cp >> 12 & 0x3F)); out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
}

// writeCString(): at most length - 1 bytes, always NUL terminated. Latin-1
// keeps the low byte of each UTF-16 unit, like Buffer.from(text, 'latin1').
void writeCString(Bytes& packet, std::size_t start, std::size_t length, const std::string& text, bool utf8) {
  Bytes bytes;
  if (utf8) {
    bytes.assign(text.begin(), text.end());
  } else {
    for (std::uint32_t cp : codePoints(text)) {
      if (cp < 0x10000) bytes.push_back(static_cast<std::uint8_t>(cp & 0xFF));
      else { const std::uint32_t v = cp - 0x10000; bytes.push_back(static_cast<std::uint8_t>((0xD800 + (v >> 10)) & 0xFF)); bytes.push_back(static_cast<std::uint8_t>((0xDC00 + (v & 0x3FF)) & 0xFF)); }
    }
  }
  std::size_t size = std::min(bytes.size(), length - 1);
  if (utf8) while (size > 0 && size < bytes.size() && (bytes[size] & 0xC0) == 0x80) size--;
  std::copy_n(bytes.begin(), size, packet.begin() + static_cast<std::ptrdiff_t>(start));
}

// cString(): up to the first NUL, decoded, control characters removed.
std::string cString(const std::uint8_t* buffer, std::size_t start, std::size_t length, bool utf8) {
  std::size_t end = start;
  while (end < start + length && buffer[end]) end++;
  std::string out;
  if (utf8) {
    for (std::size_t i = start; i < end; ++i) if (buffer[i] >= 0x20 && buffer[i] != 0x7f) out += static_cast<char>(buffer[i]);
  } else {
    for (std::size_t i = start; i < end; ++i) if (buffer[i] >= 0x20 && buffer[i] != 0x7f) appendUtf8(out, buffer[i]);
  }
  return out;
}

Bytes artHeader(std::size_t size, unsigned opcode) {
  Bytes packet(size, 0);
  std::memcpy(packet.data(), kArtnetId, 8);
  le16(packet, 8, opcode);
  return packet;
}

bool isIpv4(const std::string& ip) {
  static const std::regex pattern(R"(^(?:(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]\d|\d)\.){3}(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]\d|\d)$)");
  return std::regex_match(ip, pattern);
}
}  // namespace

int portAddress(double net, double subnet, double universe) {
  if (!isInt(net, 0, 127) || !isInt(subnet, 0, 15) || !isInt(universe, 0, 15)) throw std::out_of_range("Invalid Art-Net Net/Sub-Net/Universe.");
  return static_cast<int>(net) << 8 | static_cast<int>(subnet) << 4 | static_cast<int>(universe);
}

Bytes encodeArtDmx(double universe, double sequence, double physical, const Bytes& data) {
  if (!isInt(universe, 0, 0x7fff) || !isInt(sequence, 0, 255) || !isInt(physical, 0, 255)) throw std::out_of_range("Invalid ArtDmx universe, sequence or physical.");
  const Bytes& payload = dmxBytes(data);
  const std::size_t length = std::max<std::size_t>(2, payload.size() + (payload.size() & 1));  // even, 2..512
  Bytes packet = artHeader(18 + length, kOpDmx);
  be16(packet, 10, kArtnetVersion);
  packet[12] = static_cast<std::uint8_t>(sequence);
  packet[13] = static_cast<std::uint8_t>(physical);
  const int u = static_cast<int>(universe);
  packet[14] = static_cast<std::uint8_t>(u & 0xff);
  packet[15] = static_cast<std::uint8_t>(u >> 8);
  be16(packet, 16, static_cast<unsigned>(length));
  std::copy(payload.begin(), payload.end(), packet.begin() + 18);
  return packet;
}

Bytes encodeArtPoll(double flags, double diagPriority) {
  if (!isInt(flags, 0, 255) || !isInt(diagPriority, 0, 255)) throw std::out_of_range("Invalid ArtPoll flags.");
  Bytes packet = artHeader(14, kOpPoll);
  be16(packet, 10, kArtnetVersion);
  packet[12] = static_cast<std::uint8_t>(flags);
  packet[13] = static_cast<std::uint8_t>(diagPriority);
  return packet;
}

// Minimal Art-Net 4 ArtPollReply (239 bytes): up to 4 ports sharing one
// Net/Sub-Net; 'output' ports consume Art-Net, 'input' ports produce it.
Bytes encodePollReplyChecked(const PollReply& r) {
  if (!isIpv4(r.ip) || !isInt(r.port, 0, 65535) || !isInt(r.version, 0, 0xffff) || !isInt(r.oem, 0, 0xffff) || !isInt(r.estaMan, 0, 0xffff) || !isInt(r.bindIndex, 0, 255) ||
      !isInt(r.style, 0, 255) || r.ports.size() > 4)
    throw std::out_of_range("Invalid ArtPollReply fields.");
  Bytes packet = artHeader(239, kOpPollReply);
  int octets[4];
  std::sscanf(r.ip.c_str(), "%d.%d.%d.%d", &octets[0], &octets[1], &octets[2], &octets[3]);
  for (int i = 0; i < 4; ++i) { packet[10 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(octets[i]); packet[207 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(octets[i]); }
  le16(packet, 14, static_cast<unsigned>(r.port));
  be16(packet, 16, static_cast<unsigned>(r.version));
  std::optional<int> high;
  for (std::size_t i = 0; i < r.ports.size(); ++i) {
    const PollReplyPort& entry = r.ports[i];
    if (!isInt(entry.universe, 0, 0x7fff) || (entry.direction != "input" && entry.direction != "output")) throw std::out_of_range("Invalid ArtPollReply port.");
    const int universe = static_cast<int>(entry.universe);
    if (!high) high = universe >> 4;
    else if (*high != universe >> 4) throw std::out_of_range("ArtPollReply ports must share one Net/Sub-Net.");
    if (entry.direction == "output") { packet[174 + i] |= 0x80; packet[182 + i] = 0x80; packet[190 + i] = static_cast<std::uint8_t>(universe & 15); }
    else { packet[174 + i] |= 0x40; packet[178 + i] = 0x80; packet[186 + i] = static_cast<std::uint8_t>(universe & 15); }
  }
  packet[18] = static_cast<std::uint8_t>((high.value_or(0) >> 4) & 0x7f);
  packet[19] = static_cast<std::uint8_t>(high.value_or(0) & 15);
  be16(packet, 20, static_cast<unsigned>(r.oem));
  packet[23] = 0xd0;  // indicators normal, Port-Address set by front panel
  le16(packet, 24, static_cast<unsigned>(r.estaMan));
  writeCString(packet, 26, 18, r.shortName, false);
  writeCString(packet, 44, 64, r.longName, false);
  writeCString(packet, 108, 64, r.nodeReport, false);
  be16(packet, 172, static_cast<unsigned>(r.ports.size()));
  packet[200] = static_cast<std::uint8_t>(r.style);
  if (r.mac) std::copy(r.mac->begin(), r.mac->end(), packet.begin() + 201);
  packet[211] = static_cast<std::uint8_t>(r.bindIndex);
  packet[212] = 0x08;  // Status2: supports 15-bit Port-Address
  return packet;
}
Bytes encodeArtPollReply(const PollReply& reply) { return encodePollReplyChecked(reply); }

std::optional<ArtNetPacket> decodeArtNet(const std::uint8_t* b, std::size_t length) {
  if (!b || length < 14 || length > 1024 || std::memcmp(b, kArtnetId, 8) != 0) return std::nullopt;
  ArtNetPacket packet;
  packet.opcode = static_cast<int>(rle16(b, 8));
  if (packet.opcode == kOpDmx) {
    if (length < 20 || rbe16(b, 10) < kArtnetVersion || (b[15] & 0x80)) return std::nullopt;
    const unsigned size = rbe16(b, 16);
    if (size < 2 || size > 512 || (size & 1) || length != 18 + size) return std::nullopt;
    packet.universe = b[15] << 8 | b[14];
    packet.sequence = b[12];
    packet.physical = b[13];
    packet.data.assign(b + 18, b + length);
    return packet;
  }
  if (packet.opcode == kOpPoll) {
    if (rbe16(b, 10) < kArtnetVersion) return std::nullopt;
    packet.flags = b[12];
    packet.diagPriority = b[13];
    return packet;
  }
  if (packet.opcode == kOpPollReply) {
    if (length < 207) return std::nullopt;
    packet.netSwitch = b[18] & 0x7f;
    packet.subSwitch = b[19] & 15;
    const unsigned count = std::min(4u, rbe16(b, 172));
    for (unsigned i = 0; i < count; ++i) {
      const int base = packet.netSwitch << 8 | packet.subSwitch << 4;
      if (b[174 + i] & 0x80) packet.ports.emplace_back("output", base | (b[190 + i] & 15));
      if (b[174 + i] & 0x40) packet.ports.emplace_back("input", base | (b[186 + i] & 15));
    }
    packet.ip = std::to_string(b[10]) + "." + std::to_string(b[11]) + "." + std::to_string(b[12]) + "." + std::to_string(b[13]);
    packet.port = static_cast<int>(rle16(b, 14));
    packet.version = static_cast<int>(rbe16(b, 16));
    packet.oem = static_cast<int>(rbe16(b, 20));
    packet.status1 = b[23];
    packet.estaMan = static_cast<int>(rle16(b, 24));
    packet.shortName = cString(b, 26, 18, false);
    packet.longName = cString(b, 44, 64, false);
    packet.nodeReport = cString(b, 108, 64, false);
    packet.style = b[200];
    char mac[18];
    std::snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", b[201], b[202], b[203], b[204], b[205], b[206]);
    packet.mac = mac;
    packet.bindIndex = length > 211 ? b[211] : 0;
    return packet;
  }
  return std::nullopt;
}

std::string e131MulticastAddress(double universe) {
  if (!isInt(universe, 1, 63999)) throw std::out_of_range("sACN universe must be 1..63999.");
  const int u = static_cast<int>(universe);
  return "239.255." + std::to_string(u >> 8) + "." + std::to_string(u & 0xff);
}

Bytes encodeE131(const E131& p) {
  if (!isInt(p.universe, 1, 63999) || !isInt(p.sequence, 0, 255) || !isInt(p.priority, 0, 200) || !isInt(p.options, 0, 255) || !isInt(p.syncAddress, 0, 63999) || !isInt(p.startCode, 0, 255))
    throw std::out_of_range("Invalid E1.31 header fields.");
  if (p.cid.size() != 16) throw std::domain_error("E1.31 CID must be 16 bytes.");
  const Bytes& payload = dmxBytes(p.data);
  const std::size_t size = 126 + payload.size();
  Bytes packet(size, 0);
  // Root layer
  be16(packet, 0, 0x0010);
  be16(packet, 2, 0x0000);
  std::memcpy(packet.data() + 4, kAcnId, 12);
  be16(packet, 16, static_cast<unsigned>(0x7000 | (size - 16)));
  be32(packet, 18, 0x00000004);
  std::copy(p.cid.begin(), p.cid.end(), packet.begin() + 22);
  // Framing layer
  be16(packet, 38, static_cast<unsigned>(0x7000 | (size - 38)));
  be32(packet, 40, 0x00000002);
  writeCString(packet, 44, 64, p.sourceName, true);
  packet[108] = static_cast<std::uint8_t>(p.priority);
  be16(packet, 109, static_cast<unsigned>(p.syncAddress));
  packet[111] = static_cast<std::uint8_t>(p.sequence);
  packet[112] = static_cast<std::uint8_t>(p.options);
  be16(packet, 113, static_cast<unsigned>(p.universe));
  // DMP layer
  be16(packet, 115, static_cast<unsigned>(0x7000 | (size - 115)));
  packet[117] = 0x02;
  packet[118] = 0xa1;
  be16(packet, 119, 0x0000);
  be16(packet, 121, 0x0001);
  be16(packet, 123, static_cast<unsigned>(payload.size() + 1));
  packet[125] = static_cast<std::uint8_t>(p.startCode);
  std::copy(payload.begin(), payload.end(), packet.begin() + 126);
  return packet;
}

std::optional<E131Packet> decodeE131(const std::uint8_t* b, std::size_t size) {
  if (!b || size < 126 || size > 638) return std::nullopt;
  auto pdu = [&](std::size_t offset, std::size_t expected) { return rbe16(b, offset) == (0x7000 | expected); };
  if (rbe16(b, 0) != 0x0010 || rbe16(b, 2) != 0 || std::memcmp(b + 4, kAcnId, 12) != 0) return std::nullopt;
  if (!pdu(16, size - 16) || rbe32(b, 18) != 0x00000004) return std::nullopt;  // extended (sync/discovery) ignored
  if (!pdu(38, size - 38) || rbe32(b, 40) != 0x00000002) return std::nullopt;
  E131Packet p;
  p.priority = b[108];
  p.syncAddress = static_cast<int>(rbe16(b, 109));
  p.options = b[112];
  p.universe = static_cast<int>(rbe16(b, 113));
  if (p.priority > 200 || p.syncAddress > 63999 || p.universe < 1 || p.universe > 63999) return std::nullopt;
  if (!pdu(115, size - 115) || b[117] != 0x02 || b[118] != 0xa1 || rbe16(b, 119) != 0 || rbe16(b, 121) != 1 || rbe16(b, 123) != size - 125) return std::nullopt;
  p.sequence = b[111];
  p.preview = p.options & kE131Preview;
  p.terminated = p.options & kE131Terminated;
  p.sourceName = cString(b, 44, 64, true);
  p.cid.assign(b + 22, b + 38);
  p.startCode = b[125];
  p.data.assign(b + 126, b + size);
  return p;
}

}  // namespace prism::output
