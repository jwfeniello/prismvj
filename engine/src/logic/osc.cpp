#include "logic/osc.h"

#include <cmath>
#include <cstring>
#include <regex>
#include <stdexcept>
#include <string>

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

[[noreturn]] void fail(const char* message) { throw std::runtime_error(message); }

void appendUtf8(std::string& out, std::uint32_t code) {
  if (code < 0x80) out += static_cast<char>(code);
  else if (code < 0x800) { out += static_cast<char>(0xC0 | code >> 6); out += static_cast<char>(0x80 | (code & 0x3F)); }
  else if (code < 0x10000) { out += static_cast<char>(0xE0 | code >> 12); out += static_cast<char>(0x80 | (code >> 6 & 0x3F)); out += static_cast<char>(0x80 | (code & 0x3F)); }
  else { out += static_cast<char>(0xF0 | code >> 18); out += static_cast<char>(0x80 | (code >> 12 & 0x3F)); out += static_cast<char>(0x80 | (code >> 6 & 0x3F)); out += static_cast<char>(0x80 | (code & 0x3F)); }
}

// Buffer#toString('utf8'): the WHATWG decoder, one U+FFFD per maximal invalid subpart.
std::string decodeUtf8(const std::uint8_t* data, std::size_t length) {
  std::string out;
  std::uint32_t code = 0, needed = 0, seen = 0, lower = 0x80, upper = 0xBF;
  for (std::size_t i = 0; i < length;) {
    const std::uint8_t byte = data[i];
    if (needed == 0) {
      ++i;
      if (byte < 0x80) out += static_cast<char>(byte);
      else if (byte >= 0xC2 && byte <= 0xDF) { needed = 1; code = byte & 0x1F; }
      else if (byte >= 0xE0 && byte <= 0xEF) { lower = byte == 0xE0 ? 0xA0 : 0x80; upper = byte == 0xED ? 0x9F : 0xBF; needed = 2; code = byte & 0x0F; }
      else if (byte >= 0xF0 && byte <= 0xF4) { lower = byte == 0xF0 ? 0x90 : 0x80; upper = byte == 0xF4 ? 0x8F : 0xBF; needed = 3; code = byte & 0x07; }
      else appendUtf8(out, 0xFFFD);
      continue;
    }
    if (byte < lower || byte > upper) {
      // The byte starts over without being consumed.
      code = needed = seen = 0; lower = 0x80; upper = 0xBF;
      appendUtf8(out, 0xFFFD);
      continue;
    }
    lower = 0x80; upper = 0xBF;
    code = code << 6 | (byte & 0x3F);
    ++i;
    if (++seen == needed) { appendUtf8(out, code); code = needed = seen = 0; }
  }
  if (needed) appendUtf8(out, 0xFFFD);
  return out;
}

std::uint32_t readU32(const std::uint8_t* p) { return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3]; }

void parse(const std::uint8_t* buffer, std::size_t length, int depth, Array& messages) {
  if (length < 8 || length > 65507 || depth > 4) fail("Invalid OSC packet.");
  std::size_t cursor = 0;
  auto readString = [&] {
    const void* found = cursor < length ? std::memchr(buffer + cursor, 0, length - cursor) : nullptr;
    if (!found) fail("Invalid OSC string.");
    const std::size_t end = static_cast<const std::uint8_t*>(found) - buffer;
    if (end - cursor > 4096) fail("Invalid OSC string.");
    std::string value = decodeUtf8(buffer + cursor, end - cursor);
    const std::size_t next = (end + 4) & ~std::size_t(3);
    if (next > length) fail("Invalid OSC padding.");
    for (std::size_t i = end; i < next; ++i) if (buffer[i]) fail("Invalid OSC padding.");
    cursor = next;
    return value;
  };
  const std::string address = readString();
  if (address == "#bundle") {
    if (cursor + 8 > length) fail("Scheduled OSC bundles are not supported.");
    const std::uint64_t time = std::uint64_t(readU32(buffer + cursor)) << 32 | readU32(buffer + cursor + 4);
    if (time > 1) fail("Scheduled OSC bundles are not supported.");
    cursor += 8;
    while (cursor < length) {
      if (cursor + 4 > length) fail("Truncated OSC bundle.");
      const std::size_t size = readU32(buffer + cursor);
      cursor += 4;
      if (!size || cursor + size > length) fail("Invalid OSC bundle element.");
      parse(buffer + cursor, size, depth + 1, messages);
      cursor += size;
      if (messages.size() > 64) fail("OSC bundle exceeds 64 messages.");
    }
    return;
  }
  static const std::regex addressPattern(R"(^/[a-zA-Z0-9_/-]{1,255}$)"), tagPattern(R"(^,[ifsTFN]{0,32}$)");
  if (!std::regex_match(address, addressPattern)) fail("Invalid OSC address.");
  const std::string tags = readString();
  if (!std::regex_match(tags, tagPattern)) fail("Unsupported OSC argument types.");
  Array args;
  for (std::size_t t = 1; t < tags.size(); ++t) {
    const char tag = tags[t];
    if (tag == 's') { args.push_back(readString()); continue; }
    if (tag == 'T' || tag == 'F' || tag == 'N') { args.push_back(tag == 'N' ? Value() : Value(tag == 'T')); continue; }
    if (cursor + 4 > length) fail("Truncated OSC argument.");
    const std::uint32_t bits = readU32(buffer + cursor);
    double value;
    if (tag == 'i') value = static_cast<std::int32_t>(bits);
    else { float f; std::memcpy(&f, &bits, 4); value = f; }
    if (!std::isfinite(value)) fail("OSC values must be finite.");
    args.push_back(value);
    cursor += 4;
  }
  if (cursor != length) fail("Unexpected OSC payload.");
  messages.push_back(Object{{"address", address}, {"args", args}});
}

void appendString(std::vector<std::uint8_t>& out, const std::string& value) {
  out.insert(out.end(), value.begin(), value.end());
  const std::size_t bytes = value.size() + 1;
  out.insert(out.end(), 1 + (4 - bytes % 4) % 4, 0);
}

// value.slice(0, max) in UTF-16 units, then Buffer.from: a surrogate pair cut in
// half leaves a lone high surrogate, which encodes as U+FFFD.
std::string sliceUnits(const std::string& text, std::size_t max) {
  std::size_t units = 0, i = 0;
  while (i < text.size()) {
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    const std::size_t size = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    const std::size_t width = size == 4 ? 2 : 1;
    if (units + width > max) {
      if (width == 2 && units + 1 == max) return text.substr(0, i) + "\xEF\xBF\xBD";
      break;
    }
    units += width;
    i += size;
  }
  return text.substr(0, std::min(i, text.size()));
}

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}
}  // namespace

Value parseOSC(const std::uint8_t* data, std::size_t length) {
  Array messages;
  parse(data, data ? length : 0, 0, messages);
  return messages;
}

std::vector<std::uint8_t> encodeOSC(const Value& address, const Value& args) {
  static const std::regex addressPattern(R"(^/[\x21-\x7e]{0,254}$)");
  if (!address.isString() || !std::regex_match(address.asString(), addressPattern)) fail("Invalid OSC address.");
  if (!args.isArray() || args.asArray().size() > 16) fail("Invalid OSC arguments.");
  std::string tags = ",";
  std::vector<std::uint8_t> payload;
  for (const Value& arg : args.asArray()) {
    if (arg.isBool()) { tags += arg.asBool() ? 'T' : 'F'; continue; }
    if (arg.isString()) { tags += 's'; appendString(payload, sliceUnits(arg.asString(), 1024)); continue; }
    if (!arg.isNumber() || !std::isfinite(arg.asNumber())) fail("OSC values must be finite numbers, strings or booleans.");
    const double number = arg.asNumber();
    if (number == std::floor(number) && std::fabs(number) < 2147483648.0) { tags += 'i'; appendU32(payload, static_cast<std::uint32_t>(static_cast<std::int32_t>(number))); }
    else { tags += 'f'; const float f = static_cast<float>(number); std::uint32_t bits; std::memcpy(&bits, &f, 4); appendU32(payload, bits); }
  }
  std::vector<std::uint8_t> out;
  appendString(out, address.asString());
  appendString(out, tags);
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

}  // namespace prism::logic
