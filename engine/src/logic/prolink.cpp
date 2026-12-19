#include "logic/prolink.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "logic/registry.h"

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

const std::uint8_t kHeader[10] = {0x51, 0x73, 0x70, 0x74, 0x31, 0x57, 0x6d, 0x4a, 0x4f, 0x4c};
constexpr std::uint32_t kMagic = 0x872349ae;
enum Field : std::uint8_t { U8 = 0x0f, U16 = 0x10, U32 = 0x11, Binary = 0x14, String = 0x26 };
constexpr std::uint8_t kArgBinary = 0x03;

std::uint32_t be16(const std::uint8_t* b) { return static_cast<std::uint32_t>(b[0]) << 8 | b[1]; }
std::uint32_t be32(const std::uint8_t* b) { return static_cast<std::uint32_t>(b[0]) << 24 | static_cast<std::uint32_t>(b[1]) << 16 | static_cast<std::uint32_t>(b[2]) << 8 | b[3]; }
void appendUtf8(std::string& out, std::uint32_t cp) {
  if (cp < 0x80) out += static_cast<char>(cp);
  else if (cp < 0x800) { out += static_cast<char>(0xC0 | cp >> 6); out += static_cast<char>(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) { out += static_cast<char>(0xE0 | cp >> 12); out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
  else { out += static_cast<char>(0xF0 | cp >> 18); out += static_cast<char>(0x80 | (cp >> 12 & 0x3F)); out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
}
bool jsSpace(std::uint32_t c) { return c == 9 || c == 10 || c == 11 || c == 12 || c == 13 || c == 32 || c == 0xA0; }
// ascii(): latin1 text up to the first NUL, trimmed.
std::string ascii(const std::uint8_t* data, std::size_t length, std::size_t offset, std::size_t count) {
  std::vector<std::uint32_t> chars;
  for (std::size_t i = offset; i < std::min(length, offset + count); ++i) {
    if (data[i] == 0) break;
    chars.push_back(data[i]);
  }
  std::size_t begin = 0, end = chars.size();
  while (begin < end && jsSpace(chars[begin])) begin++;
  while (end > begin && jsSpace(chars[end - 1])) end--;
  std::string out;
  for (std::size_t i = begin; i < end; ++i) appendUtf8(out, chars[i]);
  return out;
}
std::string ipFrom(std::uint32_t v) { return std::to_string(v >> 24) + "." + std::to_string(v >> 16 & 255) + "." + std::to_string(v >> 8 & 255) + "." + std::to_string(v & 255); }
// ipTo(): (value << 8 | Number(part)) >>> 0 for each dotted part.
std::uint32_t ipTo(const std::string& address) {
  std::uint32_t value = 0;
  std::size_t start = 0;
  while (true) {
    const std::size_t dot = address.find('.', start);
    const std::string part = address.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
    double n = NAN;
    if (part.empty()) n = 0;
    else { char* end = nullptr; n = std::strtod(part.c_str(), &end); if (!end || *end) n = NAN; }
    const auto bits = std::isfinite(n) ? static_cast<std::uint32_t>(static_cast<std::int64_t>(std::trunc(n)) & 0xffffffff) : 0u;
    value = (value << 8) | bits;
    if (dot == std::string::npos) break;
    start = dot + 1;
  }
  return value;
}
bool isProLink(const std::uint8_t* data, std::size_t length) { return length > 0x0b && std::memcmp(data, kHeader, 10) == 0; }
double pitch(const std::uint8_t* b, std::size_t offset) { return (static_cast<double>(b[offset] << 16 | b[offset + 1] << 8 | b[offset + 2]) - 0x100000) / 0x100000 * 100; }
std::string playState(int code) {
  switch (code) {
    case 0x00: return "empty"; case 0x02: return "loading"; case 0x03: return "playing"; case 0x04: return "looping"; case 0x05: return "paused"; case 0x06: return "cued";
    case 0x07: return "cuing"; case 0x08: return "held"; case 0x09: return "searching"; case 0x0e: return "spun-down"; case 0x11: return "ended"; default: return "unknown";
  }
}
}  // namespace

Value parseAnnounce(const std::uint8_t* b, std::size_t length) {
  if (!isProLink(b, length) || b[0x0a] != 0x06 || length < 0x36) return Value();
  const int type = b[0x34];
  Array mac;
  for (std::size_t i = 0x26; i < 0x2c; ++i) mac.push_back(static_cast<double>(b[i]));
  return Object{{"number", static_cast<double>(b[0x24])}, {"name", ascii(b, length, 0x0c, 20)}, {"type", type == 1 ? "cdj" : type == 3 ? "mixer" : type == 4 ? "rekordbox" : "other"},
                {"mac", mac}, {"ip", ipFrom(be32(b + 0x2c))}};
}

Value parseBeat(const std::uint8_t* b, std::size_t length) {
  if (!isProLink(b, length)) return Value();
  if (b[0x0a] == 0x28 && length >= 0x60)
    return Object{{"kind", "beat"}, {"device", static_cast<double>(b[0x21])}, {"name", ascii(b, length, 0x0b, 20)}, {"nextBeatMs", static_cast<double>(be32(b + 0x24))},
                  {"pitch", pitch(b, 0x55)}, {"bpm", be16(b + 0x5a) / 100.0}, {"beatInBar", static_cast<double>(b[0x5c])}};
  if (b[0x0a] == 0x0b && length >= 0x3c)
    return Object{{"kind", "position"}, {"device", static_cast<double>(b[0x21])}, {"length", static_cast<double>(be32(b + 0x24))}, {"positionMs", static_cast<double>(be32(b + 0x28))},
                  {"pitch", static_cast<std::int32_t>(be32(b + 0x2c)) / 100.0}, {"bpm", be32(b + 0x38) / 10.0}};
  return Value();
}

Value parseStatus(const std::uint8_t* b, std::size_t length) {
  if (!isProLink(b, length) || b[0x0a] != 0x0a || length < 0xcc) return Value();
  const std::uint32_t rawBpm = be16(b + 0x92), rawBeat = be32(b + 0xa0);
  const int flags = b[0x89];
  return Object{{"device", static_cast<double>(b[0x21])}, {"name", ascii(b, length, 0x0b, 20)}, {"trackDevice", static_cast<double>(b[0x28])}, {"trackSlot", static_cast<double>(b[0x29])},
                {"trackType", static_cast<double>(b[0x2a])}, {"trackId", static_cast<double>(be32(b + 0x2c))}, {"playState", playState(b[0x7b])},
                {"playing", (flags & 0x40) != 0}, {"onAir", (flags & 0x08) != 0}, {"sync", (flags & 0x10) != 0}, {"master", (flags & 0x20) != 0},
                {"trackBpm", rawBpm == 0xffff ? Value() : Value(rawBpm / 100.0)}, {"pitch", pitch(b, 0x99)}, {"beat", rawBeat == 0xffffffffu ? Value() : Value(static_cast<double>(rawBeat))},
                {"beatInBar", static_cast<double>(b[0xa6])}, {"packet", static_cast<double>(be32(b + 0xc8))}};
}

Bytes makeAnnounce(int number, const std::string& name, const std::vector<int>& mac, const std::string& ip) {
  Bytes packet(0x36, 0);
  std::memcpy(packet.data(), kHeader, 10);
  packet[0x0a] = 0x06;
  // String(name).slice(0, 20) written as latin1: the low byte of each UTF-16 unit.
  std::size_t units = 0, at = 0x0c;
  for (std::size_t i = 0; i < name.size() && units < 20 && at < 0x20;) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    std::uint32_t cp = c;
    std::size_t n = 1;
    if (c >= 0xF0 && i + 3 < name.size()) { cp = (c & 7u) << 18 | (name[i + 1] & 0x3Fu) << 12 | (name[i + 2] & 0x3Fu) << 6 | (name[i + 3] & 0x3Fu); n = 4; }
    else if (c >= 0xE0 && i + 2 < name.size()) { cp = (c & 15u) << 12 | (name[i + 1] & 0x3Fu) << 6 | (name[i + 2] & 0x3Fu); n = 3; }
    else if (c >= 0xC0 && i + 1 < name.size()) { cp = (c & 31u) << 6 | (name[i + 1] & 0x3Fu); n = 2; }
    i += n;
    if (cp > 0xFFFF) {
      const std::uint32_t v = cp - 0x10000;
      if (units + 2 > 20) { packet[at++] = static_cast<std::uint8_t>((0xD800 + (v >> 10)) & 0xFF); break; }
      packet[at++] = static_cast<std::uint8_t>((0xD800 + (v >> 10)) & 0xFF);
      if (at < 0x20) packet[at++] = static_cast<std::uint8_t>((0xDC00 + (v & 0x3FF)) & 0xFF);
      units += 2;
    } else {
      packet[at++] = static_cast<std::uint8_t>(cp & 0xFF);
      units++;
    }
  }
  packet[0x20] = 0x01; packet[0x21] = 0x02; packet[0x22] = 0x00; packet[0x23] = 0x36;
  packet[0x24] = static_cast<std::uint8_t>(number); packet[0x25] = 0x01;
  for (std::size_t i = 0; i < 6 && i < mac.size(); ++i) packet[0x26 + i] = static_cast<std::uint8_t>(mac[i]);
  const std::uint32_t address = ipTo(ip);
  for (int i = 0; i < 4; ++i) packet[0x2c + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(address >> (24 - 8 * i));
  packet[0x30] = 0x01; packet[0x34] = 0x01;
  return packet;
}

Value interfaceFor(const Value* address, const Value& interfaces) {
  // interfaces: [[name, [entry...]]...] in the order os.networkInterfaces() lists them.
  std::vector<const Value*> all;
  if (interfaces.isArray())
    for (const Value& pair : interfaces.asArray()) {
      if (!pair.isArray() || pair.asArray().size() < 2 || !pair.asArray()[1].isArray()) continue;
      for (const Value& item : pair.asArray()[1].asArray()) {
        if (!item.isObject()) continue;
        const Value* family = item.find("family");
        const Value* internal = item.find("internal");
        const bool ipv4 = family && ((family->isString() && family->asString() == "IPv4") || (family->isNumber() && family->asNumber() == 4));
        const bool isInternal = internal && !internal->isNull() && !(internal->isBool() && !internal->asBool());
        if (ipv4 && !isInternal) all.push_back(&item);
      }
    }
  auto text = [](const Value* item, const char* key) { const Value* v = item->find(key); return v && v->isString() ? v->asString() : std::string(); };
  const Value* chosen = nullptr;
  const bool hasTarget = address && address->isString() && !address->asString().empty();
  if (hasTarget) {
    const std::uint32_t target = ipTo(address->asString());
    for (const Value* item : all)
      if (((ipTo(text(item, "address")) ^ target) & ipTo(text(item, "netmask"))) == 0) { chosen = item; break; }
  }
  if (!chosen && !all.empty()) chosen = all[0];
  if (!chosen) return Value();
  const std::uint32_t mask = ipTo(text(chosen, "netmask"));
  Array mac;
  const std::string macText = text(chosen, "mac");
  std::size_t start = 0;
  while (true) {
    const std::size_t colon = macText.find(':', start);
    const std::string part = macText.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
    char* end = nullptr;
    const long v = part.empty() ? 0 : std::strtol(part.c_str(), &end, 16);
    mac.push_back(static_cast<double>(part.empty() || end == part.c_str() ? 0 : v));
    if (colon == std::string::npos) break;
    start = colon + 1;
  }
  return Object{{"address", text(chosen, "address")}, {"mac", mac}, {"broadcast", ipFrom((ipTo(text(chosen, "address")) & mask) | ~mask)}};
}

Bytes dbMessage(std::uint32_t transaction, std::uint32_t type, const std::vector<std::uint32_t>& args) {
  Bytes out;
  auto u32 = [&](std::uint32_t v) { out.push_back(U32); for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<std::uint8_t>(v >> s)); };
  u32(kMagic);
  u32(transaction);
  out.push_back(U16); out.push_back(static_cast<std::uint8_t>(type >> 8)); out.push_back(static_cast<std::uint8_t>(type));
  out.push_back(U8); out.push_back(static_cast<std::uint8_t>(args.size()));
  out.push_back(Binary); out.push_back(0); out.push_back(0); out.push_back(0); out.push_back(12);
  for (std::size_t i = 0; i < 12; ++i) out.push_back(i < args.size() ? 0x06 : 0);
  for (std::uint32_t arg : args) u32(arg);
  return out;
}

namespace {
struct Stream {
  const std::uint8_t* data;
  std::size_t length, at = 0;
  bool need(std::size_t count) const { return at + count <= length; }
};
// A field, or nothing when the stream ends first.
std::optional<Value> field(Stream& s) {
  if (!s.need(1)) return std::nullopt;
  const std::uint8_t type = s.data[s.at++];
  if (type == U8) { if (!s.need(1)) return std::nullopt; return Value(static_cast<double>(s.data[s.at++])); }
  if (type == U16) { if (!s.need(2)) return std::nullopt; const double v = be16(s.data + s.at); s.at += 2; return Value(v); }
  if (type == U32) { if (!s.need(4)) return std::nullopt; const double v = be32(s.data + s.at); s.at += 4; return Value(v); }
  if (!s.need(4)) return std::nullopt;
  const std::uint32_t length = be32(s.data + s.at);
  s.at += 4;
  if (type == Binary) {
    if (length > 1024 * 1024) throw std::runtime_error("Field too large.");
    if (!s.need(length)) return std::nullopt;
    Array bytes;
    for (std::uint32_t i = 0; i < length; ++i) bytes.push_back(static_cast<double>(s.data[s.at + i]));
    s.at += length;
    return Value(Object{{"$bytes", bytes}});
  }
  if (type == String) {
    if (length > 4096) throw std::runtime_error("Field too large.");
    if (!s.need(static_cast<std::size_t>(length) * 2)) return std::nullopt;
    // UTF-16BE, trailing NULs removed.
    std::vector<std::uint16_t> units;
    for (std::uint32_t i = 0; i < length; ++i) units.push_back(static_cast<std::uint16_t>(be16(s.data + s.at + i * 2)));
    s.at += static_cast<std::size_t>(length) * 2;
    while (!units.empty() && units.back() == 0) units.pop_back();
    std::string out;
    for (std::size_t i = 0; i < units.size(); ++i) {
      std::uint32_t u = units[i];
      if (u >= 0xD800 && u < 0xDC00 && i + 1 < units.size() && units[i + 1] >= 0xDC00 && units[i + 1] < 0xE000) { u = 0x10000 + ((u - 0xD800) << 10) + (units[i + 1] - 0xDC00); ++i; }
      else if (u >= 0xD800 && u < 0xE000) u = 0xFFFD;
      appendUtf8(out, u);
    }
    return Value(out);
  }
  char hex[8];
  std::snprintf(hex, sizeof hex, "%x", type);
  throw std::runtime_error(std::string("Unknown field type 0x") + hex + ".");
}
}  // namespace

std::optional<Decoded> decodeDbMessage(const std::uint8_t* data, std::size_t length) {
  Stream s{data, length};
  const auto magic = field(s);
  if (!magic) return std::nullopt;
  if (!magic->isNumber() || magic->asNumber() != kMagic) throw std::runtime_error("Unexpected data from player.");
  const auto transaction = field(s), type = field(s), count = field(s), argTypes = field(s);
  if (!transaction || !type || !count || !argTypes) return std::nullopt;
  Array args;
  const double n = count->isNumber() ? count->asNumber() : 0;
  const Value* types = argTypes->isObject() ? argTypes->find("$bytes") : nullptr;
  for (double index = 0; index < n; ++index) {
    const std::size_t i = static_cast<std::size_t>(index);
    const bool binary = types && types->isArray() && i < types->asArray().size() && types->asArray()[i].asNumber() == kArgBinary;
    // Empty binary arguments are left out after a zero length.
    if (binary && i > 0 && args[i - 1].isNumber() && args[i - 1].asNumber() == 0) { args.push_back(Object{{"$bytes", Array{}}}); continue; }
    const auto arg = field(s);
    if (!arg) return std::nullopt;
    args.push_back(*arg);
  }
  return Decoded{Object{{"transaction", *transaction}, {"type", *type}, {"args", args}}, s.at};
}

Value trackFromItems(double trackId, const Value& items) {
  Object track{{"id", trackId}};
  if (!items.isArray()) return track;
  auto label = [](const Value* v, std::size_t max) {
    if (!v || v->isNull() || (v->isString() && v->asString().empty()) || (v->isNumber() && v->asNumber() == 0)) return std::string();
    return sliceUtf16(v->isString() ? v->asString() : json::serialize(*v), max);
  };
  auto number = [](const Value* v) { return v && v->isNumber() ? v->asNumber() : NAN; };
  for (const Value& item : items.asArray()) {
    const Value* type = item.find("type");
    if (!type || !type->isNumber() || type->asNumber() != 0x4101) break;
    const Value* argsValue = item.find("args");
    const Array empty;
    const Array& args = argsValue && argsValue->isArray() ? argsValue->asArray() : empty;
    auto at = [&](std::size_t i) -> const Value* { return i < args.size() ? &args[i] : nullptr; };
    const double kindRaw = number(at(6));
    const int kind = std::isfinite(kindRaw) ? static_cast<int>(static_cast<std::int64_t>(kindRaw) & 0xffff) : 0;
    const Value* main = at(1);
    const Value* text = at(3);
    if (kind == 0x04) track["title"] = label(text, 200);
    else if (kind == 0x07) track["artist"] = label(text, 200);
    else if (kind == 0x02) track["album"] = label(text, 200);
    else if (kind == 0x06) track["genre"] = label(text, 100);
    else if (kind == 0x0f) track["key"] = label(text, 20);
    else if (kind == 0x0e) track["label"] = label(text, 100);
    else if (kind == 0x0b) { const double d = number(main); track["duration"] = d && std::isfinite(d) ? Value(d) : Value(); }
    else if (kind == 0x0d) { const double t = number(main); const double bpm = (t && std::isfinite(t) ? t : 0) / 100; track["bpm"] = bpm ? Value(bpm) : Value(); }
  }
  return track;
}

}  // namespace prism::logic
