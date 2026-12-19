#include "logic/track_triggers.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <regex>
#include <set>
#include <vector>

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

// UTF-8 <-> code points.
std::u32string decode(const std::string& s) {
  std::u32string out;
  for (std::size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    char32_t cp = c;
    std::size_t n = 1;
    if (c >= 0xF0 && i + 3 < s.size() + 0) { cp = (c & 7u) << 18 | (s[i + 1] & 0x3Fu) << 12 | (s[i + 2] & 0x3Fu) << 6 | (s[i + 3] & 0x3Fu); n = 4; }
    else if (c >= 0xE0 && i + 2 < s.size()) { cp = (c & 15u) << 12 | (s[i + 1] & 0x3Fu) << 6 | (s[i + 2] & 0x3Fu); n = 3; }
    else if (c >= 0xC0 && i + 1 < s.size()) { cp = (c & 31u) << 6 | (s[i + 1] & 0x3Fu); n = 2; }
    out.push_back(cp);
    i += n;
  }
  return out;
}
std::string encode(const std::u32string& s) {
  std::string out;
  for (char32_t cp : s) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) { out += static_cast<char>(0xC0 | cp >> 6); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += static_cast<char>(0xE0 | cp >> 12); out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else { out += static_cast<char>(0xF0 | cp >> 18); out += static_cast<char>(0x80 | (cp >> 12 & 0x3F)); out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
  }
  return out;
}
// JavaScript's \s and String.prototype.trim whitespace.
bool isSpace(char32_t c) {
  return c == 9 || c == 10 || c == 11 || c == 12 || c == 13 || c == 32 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
         c == 0x3000 || c == 0xFEFF;
}
// text(): trimmed, then slice(0, max) in UTF-16 units.
std::u32string text(const Value* value, std::size_t max) {
  if (!value || !value->isString()) return {};
  std::u32string s = decode(value->asString());
  std::size_t begin = 0, end = s.size();
  while (begin < end && isSpace(s[begin])) begin++;
  while (end > begin && isSpace(s[end - 1])) end--;
  std::u32string out;
  std::size_t units = 0;
  for (std::size_t i = begin; i < end; ++i) {
    const std::size_t width = s[i] > 0xFFFF ? 2 : 1;
    if (units + width > max) break;
    units += width;
    out.push_back(s[i]);
  }
  return out;
}
std::u32string fold(const Value* value) {
  std::u32string out;
  bool space = false;
  for (char32_t c : text(value, 200)) {
    if (isSpace(c)) { space = true; continue; }
    if (space) { out.push_back(U' '); space = false; }
    out.push_back(c <= 0xFFFF ? static_cast<char32_t>(std::towlower(static_cast<wint_t>(c))) : c);
  }
  if (space) out.push_back(U' ');
  return out;
}
double toNumber(const Value* v) {
  if (!v) return NAN;
  if (v->isNumber()) return v->asNumber();
  if (v->isNull()) return 0;
  if (v->isBool()) return v->asBool() ? 1 : 0;
  if (v->isString()) {
    const std::string& s = v->asString();
    if (s.find_first_not_of(" \t\n\r") == std::string::npos) return 0;
    char* end = nullptr;
    const double d = std::strtod(s.c_str(), &end);
    while (end && (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r')) ++end;
    return end && *end == 0 ? d : NAN;
  }
  return NAN;
}
bool truthy(const Value* v) {
  if (!v || v->isNull()) return false;
  if (v->isBool()) return v->asBool();
  if (v->isNumber()) return v->asNumber() != 0 && !std::isnan(v->asNumber());
  if (v->isString()) return !v->asString().empty();
  return true;
}
const Value* member(const Value& v, const char* key) { return v.isObject() ? v.find(key) : nullptr; }
bool validId(const Value* v) {
  static const std::regex pattern("^[A-Za-z0-9_-]{1,64}$");
  // ID.test(item.id || ''): a non-string id is converted by test(); only strings can match here.
  if (!v || !truthy(v)) return false;
  if (v->isString()) return std::regex_match(v->asString(), pattern);
  if (v->isNumber()) { const std::string s = json::serialize(*v); return std::regex_match(s, pattern); }
  return false;
}
}  // namespace

Value normalizeTrackTriggers(const Value& value) {
  if (!value.isArray()) return Array{};
  std::set<std::string> seen;
  Array out;
  std::size_t index = 0;
  for (const Value& item : value.asArray()) {
    if (index++ >= static_cast<std::size_t>(kTriggerLimit)) break;
    if (!item.isObject() || !validId(member(item, "id")) || !validId(member(item, "clipId"))) continue;
    const std::string id = member(item, "id")->isString() ? member(item, "id")->asString() : json::serialize(*member(item, "id"));
    if (seen.count(id)) continue;
    seen.insert(id);
    const std::u32string title = text(member(item, "title"), 200), artist = text(member(item, "artist"), 200);
    const Value* trackValue = member(item, "trackId");
    const double trackId = trackValue && trackValue->isNumber() && std::isfinite(trackValue->asNumber()) && trackValue->asNumber() == std::floor(trackValue->asNumber()) && trackValue->asNumber() > 0 ? trackValue->asNumber() : 0;
    if (title.empty() && !trackId) continue;
    const double offset = toNumber(member(item, "offset"));
    const Value* sync = member(item, "sync");
    const Value* stop = member(item, "stopWithTrack");
    out.push_back(Object{{"id", *member(item, "id")}, {"title", encode(title)}, {"artist", encode(artist)}, {"trackId", trackId}, {"clipId", *member(item, "clipId")},
                         {"sync", !(sync && sync->isBool() && !sync->asBool())}, {"offset", std::isfinite(offset) ? std::min(3600.0, std::max(-3600.0, offset)) : 0},
                         {"stopWithTrack", !(stop && stop->isBool() && !stop->asBool())}});
  }
  return out;
}

bool triggerMatches(const Value& trigger, const Value& player) {
  if (!truthy(member(player, "trackId"))) return false;
  if (truthy(member(trigger, "title"))) {
    const Value* track = member(player, "track");
    if (!track || !truthy(member(*track, "title")) || fold(member(*track, "title")) != fold(member(trigger, "title"))) return false;
    return !truthy(member(trigger, "artist")) || fold(member(*track, "artist")) == fold(member(trigger, "artist"));
  }
  // trigger.trackId === player.trackId (strict).
  const Value* a = member(trigger, "trackId");
  const Value* b = member(player, "trackId");
  if (!a || !b) return false;
  if (a->isNumber() && b->isNumber()) return a->asNumber() == b->asNumber();
  if (a->isString() && b->isString()) return a->asString() == b->asString();
  return false;
}

std::optional<std::pair<std::size_t, bool>> playerFor(const Value& trigger, const Value& players, bool requireOnAir) {
  if (!players.isArray()) return std::nullopt;
  auto live = [&](const Value& p) { return truthy(member(p, "playing")) && (!requireOnAir || truthy(member(p, "onAir"))); };
  std::vector<std::size_t> candidates;
  for (std::size_t i = 0; i < players.asArray().size(); ++i) if (triggerMatches(trigger, players.asArray()[i])) candidates.push_back(i);
  if (candidates.empty()) return std::nullopt;
  const Array& list = players.asArray();
  // (live(b) - live(a)) || (b.master - a.master) || (a.number - b.number), stable.
  std::stable_sort(candidates.begin(), candidates.end(), [&](std::size_t ia, std::size_t ib) {
    const Value &a = list[ia], &b = list[ib];
    double d = static_cast<double>(live(b)) - static_cast<double>(live(a));
    if (d == 0 || std::isnan(d)) d = toNumber(member(b, "master")) - toNumber(member(a, "master"));
    if (d == 0 || std::isnan(d)) d = toNumber(member(a, "number")) - toNumber(member(b, "number"));
    return d < 0;  // a before b when the comparator is negative
  });
  return std::pair{candidates[0], live(list[candidates[0]])};
}

double clipPosition(const Value& trigger, const Value& player, const Value& clip, double elapsed) {
  auto num = [](const Value* v) { const double n = toNumber(v); return std::isnan(n) ? 0.0 : n; };  // Number(x) || 0
  const double duration = std::max(0.01, num(member(clip, "duration")) ? num(member(clip, "duration")) : 0.01);
  const double rate = 1 + num(member(player, "pitch")) / 100;
  const double seconds = num(member(player, "position")) + (truthy(member(player, "playing")) ? std::max(0.0, elapsed) * rate : 0) + toNumber(member(trigger, "offset"));
  const Value* in = member(clip, "inPoint");
  const Value* outPoint = member(clip, "outPoint");
  const double lo = in && in->isNumber() && std::isfinite(in->asNumber()) ? in->asNumber() : 0, hi = outPoint && outPoint->isNumber() && std::isfinite(outPoint->asNumber()) ? outPoint->asNumber() : 1;
  const double span = std::max(1e-6, hi - lo);
  const double normalized = seconds / duration;
  return lo + std::fmod(std::fmod(normalized - lo, span) + span, span);
}

std::string trackLabel(const Value& trigger) {
  const Value* title = member(trigger, "title");
  const Value* artist = member(trigger, "artist");
  auto str = [](const Value* v) { return v && v->isString() ? v->asString() : v && v->isNumber() ? json::serialize(*v) : std::string(); };
  if (truthy(title)) return str(title) + (truthy(artist) ? " \xE2\x80\x94 " + str(artist) : "");
  const Value* id = member(trigger, "trackId");
  return "Track #" + (id ? (id->isString() ? id->asString() : json::serialize(*id)) : std::string("undefined"));
}

}  // namespace prism::logic
