#include "output/dmx.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <regex>
#include <set>
#include <stdexcept>

namespace prism::output {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr int kLumiverses = 64, kUniverses = 64, kFixtures = 1024, kColumns = 1024, kRows = 1024, kPixelsPerFixture = 8192, kSamplesPerFixture = 262144;
const std::vector<std::string> kProtocols{"artnet", "sacn"}, kOrders{"row-major", "column-major", "snake", "column-snake"}, kWhiteModes{"extract", "add", "off"};
enum Component { R = 0, G, B, W, A, D, L };
// Channel letters: r g b; w white; a amber; d dimmer (fixture brightness); l luminance.
const std::vector<std::pair<std::string, std::string>> kLayouts{
    {"rgb", "rgb"}, {"rbg", "rbg"}, {"grb", "grb"}, {"gbr", "gbr"}, {"brg", "brg"}, {"bgr", "bgr"}, {"rgbw", "rgbw"}, {"grbw", "grbw"},
    {"bgrw", "bgrw"}, {"wrgb", "wrgb"}, {"rgba", "rgba"}, {"w", "l"}, {"dimmer-rgb", "drgb"}, {"rgb-dimmer", "rgbd"}, {"dimmer-rgbw", "drgbw"}};

double jsRound(double value) { return std::floor(value + 0.5); }
bool plain(const Value* v) { return v && v->isObject(); }
bool finite(const Value* v) { return v && v->isNumber() && std::isfinite(v->asNumber()); }
std::string pick(const Value* v, const std::vector<std::string>& allowed, const std::string& fallback) {
  return v && v->isString() && std::find(allowed.begin(), allowed.end(), v->asString()) != allowed.end() ? v->asString() : fallback;
}
bool boolean(const Value* v, bool fallback) { return v && v->isBool() ? v->asBool() : fallback; }
double num(const Value* v, double min, double max, double fallback) { return finite(v) ? std::min(max, std::max(min, v->asNumber())) : fallback; }
double integer(const Value* v, double min, double max, double fallback) { return finite(v) ? std::min(max, std::max(min, jsRound(v->asNumber()))) : fallback; }
double port(const Value* v, double fallback) {
  if (!finite(v)) return fallback;
  const double p = v->asNumber();
  return p == std::floor(p) && p >= 1024 && p <= 65535 ? p : fallback;
}
bool validId(const Value* v) {
  static const std::regex pattern("^[A-Za-z0-9_.:-]{1,64}$");
  return v && v->isString() && std::regex_match(v->asString(), pattern);
}
std::optional<std::string> ipv4(const Value* v) {
  static const std::regex pattern(R"(^(?:(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)\.){3}(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)$)");
  if (!v || !v->isString() || !std::regex_match(v->asString(), pattern) || v->asString() == "0.0.0.0") return std::nullopt;
  return v->asString();
}
// String.prototype.slice(0, max) in UTF-16 code units.
std::string sliceUtf16(const std::string& text, std::size_t max) {
  std::size_t units = 0, i = 0;
  while (i < text.size()) {
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    const std::size_t length = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    if (units + (length == 4 ? 2 : 1) > max) break;
    units += length == 4 ? 2 : 1;
    i += length;
  }
  return text.substr(0, std::min(i, text.size()));
}
// label(): control characters removed, trimmed, at most 64 units, else the fallback.
std::string label(const Value* v, const std::string& fallback) {
  if (!v || !v->isString()) return fallback;
  std::string text;
  for (char c : v->asString()) if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f) text += c;
  const auto isSpace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
  std::size_t begin = 0, end = text.size();
  while (begin < end && isSpace(static_cast<unsigned char>(text[begin]))) begin++;
  while (end > begin && isSpace(static_cast<unsigned char>(text[end - 1]))) end--;
  // U+00A0 and U+FEFF also count as whitespace for String.prototype.trim.
  auto strip = [&](const std::string& marker) {
    bool changed = true;
    while (changed) {
      changed = false;
      if (end - begin >= marker.size() && text.compare(begin, marker.size(), marker) == 0) { begin += marker.size(); changed = true; }
      if (end - begin >= marker.size() && text.compare(end - marker.size(), marker.size(), marker) == 0) { end -= marker.size(); changed = true; }
      while (begin < end && isSpace(static_cast<unsigned char>(text[begin]))) { begin++; changed = true; }
      while (end > begin && isSpace(static_cast<unsigned char>(text[end - 1]))) { end--; changed = true; }
    }
  };
  strip("\xC2\xA0");
  strip("\xEF\xBB\xBF");
  const std::string result = sliceUtf16(text.substr(begin, end - begin), 64);
  return result.empty() ? fallback : result;
}
Array list(const Value* v, std::size_t max) {
  if (!v || !v->isArray()) return {};
  const Array& items = v->asArray();
  return Array(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(std::min(max, items.size())));
}
std::pair<int, int> universeRange(const std::string& protocol) { return protocol == "sacn" ? std::pair{1, 63999} : std::pair{0, 32767}; }
int defaultPort(const std::string& protocol) { return protocol == "sacn" ? 5568 : 6454; }
std::vector<int> layoutCodes(const std::string& channels) {
  std::string letters = "rgb";
  for (const auto& [name, code] : kLayouts) if (name == channels) letters = code;
  std::vector<int> out;
  for (char c : letters) out.push_back(c == 'r' ? R : c == 'g' ? G : c == 'b' ? B : c == 'w' ? W : c == 'a' ? A : c == 'd' ? D : L);
  return out;
}
double field(const Value& v, const char* key) { const Value* f = v.find(key); return f && f->isNumber() ? f->asNumber() : NAN; }
std::string text(const Value& v, const char* key) { const Value* f = v.find(key); return f && f->isString() ? f->asString() : ""; }
bool flag(const Value& v, const char* key) { const Value* f = v.find(key); return f && f->isBool() && f->asBool(); }

struct Span {
  int first, last, start, footprint;
};
Span fixtureSpan(const Value& lumiverse, const Value& fixture) {
  const int start = static_cast<int>(field(fixture, "startChannel")) - 1, footprint = fixtureFootprint(fixture);
  const int universe = static_cast<int>(field(lumiverse, "universe"));
  return {universe, universe + static_cast<int>(std::floor((start + footprint - 1) / 512.0)), start, footprint};
}

Value normalizeRect(const Value* v) {
  if (!plain(v)) return Object{{"x", 0}, {"y", 0}, {"width", 16}, {"height", 16}};
  return Object{{"x", num(v->find("x"), -65536, 65536, 0)}, {"y", num(v->find("y"), -65536, 65536, 0)}, {"width", num(v->find("width"), 0.001, 65536, 16)},
                {"height", num(v->find("height"), 0.001, 65536, 16)}};
}

Value normalizeInput(const Value* v) {
  const Value* src = plain(v) ? v : nullptr;
  auto get = [&](const char* key) { return src ? src->find(key) : nullptr; };
  const std::string protocol = pick(get("protocol"), kProtocols, "artnet");
  const auto [min, max] = universeRange(protocol);
  const Value* bind = get("bindAddress");
  const std::string bindAddress = bind && bind->isString() && bind->asString() == "0.0.0.0" ? "0.0.0.0" : ipv4(bind).value_or("0.0.0.0");
  return Object{{"enabled", boolean(get("enabled"), false)}, {"protocol", protocol}, {"port", port(get("port"), defaultPort(protocol))}, {"bindAddress", bindAddress},
                {"universe", integer(get("universe"), min, max, min)}, {"channelOffset", integer(get("channelOffset"), 0, 511, 0)}};
}

std::vector<std::pair<const Value*, const Value*>> activeFixtures(const Value& cfg) {
  std::map<std::string, const Value*> lumiverses;
  for (const Value& lumiverse : cfg.find("lumiverses")->asArray()) lumiverses[text(lumiverse, "id")] = &lumiverse;
  std::vector<std::pair<const Value*, const Value*>> result;
  for (const Value& fixture : cfg.find("fixtures")->asArray()) {
    const auto found = lumiverses.find(text(fixture, "lumiverseId"));
    if (flag(fixture, "enabled") && found != lumiverses.end() && flag(*found->second, "enabled")) result.emplace_back(&fixture, found->second);
  }
  return result;
}

std::array<std::pair<double, double>, 4> corners(const Value& fixture) {
  const Value& r = *fixture.find("rect");
  const double x = field(r, "x"), y = field(r, "y"), width = field(r, "width"), height = field(r, "height");
  const double cx = x + width / 2, cy = y + height / 2, angle = field(fixture, "rotation") * 3.14159265358979323846 / 180;
  const double c = std::cos(angle), s = std::sin(angle), hw = width / 2, hh = height / 2;
  std::array<std::pair<double, double>, 4> out;
  const double local[4][2] = {{-hw, -hh}, {hw, -hh}, {hw, hh}, {-hw, hh}};
  for (int i = 0; i < 4; ++i) out[static_cast<std::size_t>(i)] = {cx + local[i][0] * c - local[i][1] * s, cy + local[i][0] * s + local[i][1] * c};
  return out;
}

std::array<std::uint8_t, 256> buildLut(double gamma, double gain, double blackLevel) {
  std::array<std::uint8_t, 256> lut{};
  const double floor = blackLevel * 255;
  for (int i = 1; i < 256; ++i) {
    const double value = 255 * gain * std::pow(i / 255.0, gamma);
    lut[static_cast<std::size_t>(i)] = value < floor ? 0 : static_cast<std::uint8_t>(std::min(255.0, jsRound(value)));
  }
  return lut;
}
}  // namespace

Value dmxConstants() {
  auto strings = [](const std::vector<std::string>& values) { Array out; for (const auto& v : values) out.push_back(v); return out; };
  Array layouts;
  for (const auto& [name, code] : kLayouts) { (void)code; layouts.push_back(name); }
  return Object{{"DMX_LIMITS", Object{{"lumiverses", kLumiverses}, {"universes", kUniverses}, {"fixtures", kFixtures}, {"columns", kColumns}, {"rows", kRows},
                                     {"pixelsPerFixture", kPixelsPerFixture}, {"samplesPerFixture", kSamplesPerFixture}}},
                {"DMX_PROTOCOLS", strings(kProtocols)}, {"DMX_ORDERS", strings(kOrders)}, {"DMX_WHITE_MODES", strings(kWhiteModes)}, {"DMX_CHANNEL_LAYOUTS", layouts},
                {"DMX_UNIVERSE_RANGE", Object{{"artnet", Array{0, 32767}}, {"sacn", Array{1, 63999}}}}, {"DMX_DEFAULT_PORT", Object{{"artnet", 6454}, {"sacn", 5568}}}};
}

int fixtureFootprint(const Value& fixture) {
  return static_cast<int>(field(fixture, "columns") * field(fixture, "rows")) * static_cast<int>(layoutCodes(text(fixture, "channels")).size());
}

Value normalizeDmxConfig(const Value& input) {
  const Value* src = plain(&input) ? &input : nullptr;
  auto get = [&](const char* key) { return src ? src->find(key) : nullptr; };
  const std::string protocol = pick(get("protocol"), kProtocols, "artnet");
  const auto [min, max] = universeRange(protocol);
  const std::string host = ipv4(get("host")).value_or(protocol == "artnet" ? "255.255.255.255" : "");  // "" = sACN multicast
  Array lumiverses, fixtures;
  std::map<std::string, Value> byId;
  std::set<int> baseUniverses;
  for (const Value& raw : list(get("lumiverses"), 256)) {
    if (lumiverses.size() >= static_cast<std::size_t>(kLumiverses)) break;
    if (!raw.isObject() || !validId(raw.find("id")) || byId.count(raw.find("id")->asString())) continue;
    const int universe = static_cast<int>(integer(raw.find("universe"), min, max, min));
    if (baseUniverses.count(universe)) continue;
    const std::string id = raw.find("id")->asString();
    Value lumiverse = Object{{"id", id}, {"name", label(raw.find("name"), id)}, {"universe", universe}, {"host", ipv4(raw.find("host")).value_or("")},
                             {"enabled", boolean(raw.find("enabled"), true)}, {"brightness", num(raw.find("brightness"), 0, 1, 1)}, {"delay", integer(raw.find("delay"), 0, 1000, 40)}};
    byId[id] = lumiverse;
    baseUniverses.insert(universe);
    lumiverses.push_back(lumiverse);
  }
  std::set<std::string> ids;
  std::set<int> used;
  for (const Value& raw : list(get("fixtures"), static_cast<std::size_t>(kFixtures) * 4)) {
    if (fixtures.size() >= static_cast<std::size_t>(kFixtures)) break;
    if (!raw.isObject() || !validId(raw.find("id")) || ids.count(raw.find("id")->asString())) continue;
    const Value* lumiverseId = raw.find("lumiverseId");
    if (!lumiverseId || !lumiverseId->isString() || !byId.count(lumiverseId->asString())) continue;
    const std::string id = raw.find("id")->asString();
    std::vector<std::string> names;
    for (const auto& [name, code] : kLayouts) { (void)code; names.push_back(name); }
    Value fixture = Object{{"id", id}, {"name", label(raw.find("name"), id)}, {"lumiverseId", lumiverseId->asString()}, {"enabled", boolean(raw.find("enabled"), true)},
                           {"startChannel", integer(raw.find("startChannel"), 1, 512, 1)}, {"rect", normalizeRect(raw.find("rect"))}, {"rotation", num(raw.find("rotation"), -360, 360, 0)},
                           {"columns", integer(raw.find("columns"), 1, kColumns, 1)}, {"rows", integer(raw.find("rows"), 1, kRows, 1)}, {"order", pick(raw.find("order"), kOrders, "row-major")},
                           {"flipH", boolean(raw.find("flipH"), false)}, {"flipV", boolean(raw.find("flipV"), false)}, {"channels", pick(raw.find("channels"), names, "rgb")},
                           {"brightness", num(raw.find("brightness"), 0, 1, 1)}, {"gamma", num(raw.find("gamma"), 0.1, 4, 1)},
                           {"whiteMode", pick(raw.find("whiteMode"), kWhiteModes, "extract")}, {"blackLevel", num(raw.find("blackLevel"), 0, 1, 0)}};
    if (field(fixture, "columns") * field(fixture, "rows") > kPixelsPerFixture) continue;
    const Span span = fixtureSpan(byId[lumiverseId->asString()], fixture);
    if (span.last > max) continue;
    int added = 0;
    for (int u = span.first; u <= span.last; ++u) if (!used.count(u)) added++;
    if (used.size() + static_cast<std::size_t>(added) > static_cast<std::size_t>(kUniverses)) continue;
    for (int u = span.first; u <= span.last; ++u) used.insert(u);
    ids.insert(id);
    fixtures.push_back(fixture);
  }
  return Object{{"version", 1}, {"enabled", boolean(get("enabled"), false)}, {"protocol", protocol}, {"host", host}, {"port", port(get("port"), defaultPort(protocol))},
                {"rate", num(get("rate"), 1, 100, 44)}, {"lumiverses", lumiverses}, {"fixtures", fixtures}, {"input", normalizeInput(get("input"))}};
}

std::vector<std::pair<int, std::string>> dmxUniverseRoutes(const Value& config) {
  const Value cfg = normalizeDmxConfig(config);
  std::vector<std::pair<int, std::string>> routes;
  std::set<int> seen;
  for (const auto& [fixture, lumiverse] : activeFixtures(cfg)) {
    const Span span = fixtureSpan(*lumiverse, *fixture);
    for (int u = span.first; u <= span.last; ++u) if (seen.insert(u).second) routes.emplace_back(u, text(*lumiverse, "host"));
  }
  return routes;
}

std::vector<std::pair<std::string, std::string>> findChannelOverlaps(const Value& config) {
  const Value cfg = normalizeDmxConfig(config);
  std::map<std::string, const Value*> lumiverses;
  for (const Value& lumiverse : cfg.find("lumiverses")->asArray()) lumiverses[text(lumiverse, "id")] = &lumiverse;
  struct Range { std::string id; long long begin, end; };
  std::vector<Range> ranges;
  for (const Value& fixture : cfg.find("fixtures")->asArray()) {
    const Span span = fixtureSpan(*lumiverses[text(fixture, "lumiverseId")], fixture);
    const long long begin = static_cast<long long>(span.first) * 512 + span.start;
    ranges.push_back({text(fixture, "id"), begin, begin + span.footprint - 1});
  }
  std::stable_sort(ranges.begin(), ranges.end(), [](const Range& a, const Range& b) { return a.begin < b.begin; });
  std::vector<std::pair<std::string, std::string>> overlaps;
  for (std::size_t i = 0; i < ranges.size() && overlaps.size() < 1024; ++i)
    for (std::size_t j = i + 1; j < ranges.size() && ranges[j].begin <= ranges[i].end; ++j) overlaps.emplace_back(ranges[i].id, ranges[j].id);
  if (overlaps.size() > 1024) overlaps.resize(1024);
  return overlaps;
}

std::optional<std::array<int, 4>> fixtureSampleRect(const Value& config, int width, int height) {
  constexpr double kEps = 1e-6;
  const Value cfg = normalizeDmxConfig(config);
  double minX = INFINITY, minY = INFINITY, maxX = -INFINITY, maxY = -INFINITY;
  for (const auto& [fixture, lumiverse] : activeFixtures(cfg)) {
    (void)lumiverse;
    for (const auto& [px, py] : corners(*fixture)) { minX = std::min(minX, px); maxX = std::max(maxX, px); minY = std::min(minY, py); maxY = std::max(maxY, py); }
  }
  if (minX == INFINITY) return std::nullopt;
  int x0 = static_cast<int>(std::floor(minX + kEps)), y0 = static_cast<int>(std::floor(minY + kEps)), x1 = static_cast<int>(std::ceil(maxX - kEps)), y1 = static_cast<int>(std::ceil(maxY - kEps));
  if (width > 0) { x0 = std::max(0, x0); x1 = std::min(width, x1); }
  if (height > 0) { y0 = std::max(0, y0); y1 = std::min(height, y1); }
  if (x1 > x0 && y1 > y0) return std::array<int, 4>{x0, y0, x1 - x0, y1 - y0};
  return std::nullopt;
}

// ---- Sampling ----

void DmxSampler::clear() {
  geometry_.clear();
  outputs_.clear();
  plan_.clear();
  planned_ = false;
  frame_.reset();
}

void DmxSampler::buildPlan(const Value& config) {
  const Value cfg = normalizeDmxConfig(config);
  const Frame& frame = *frame_;
  std::set<std::string> seen;
  std::vector<std::pair<Item, std::vector<int>>> items;
  std::vector<int> universes;
  for (const auto& [fixturePointer, lumiversePointer] : activeFixtures(cfg)) {
    const Value& fixture = *fixturePointer;
    const Value& lumiverse = *lumiversePointer;
    const Value& rect = *fixture.find("rect");
    const std::string signature = json::serialize(Array{field(rect, "x"), field(rect, "y"), field(rect, "width"), field(rect, "height"), field(fixture, "rotation"),
                                                        field(fixture, "columns"), field(fixture, "rows"), text(fixture, "order"), flag(fixture, "flipH"), flag(fixture, "flipV"),
                                                        frame.width, frame.height, frame.flipY, frame.rx, frame.ry, frame.rw, frame.rh});
    const std::string id = text(fixture, "id");
    auto cached = geometry_.find(id);
    if (cached == geometry_.end() || cached->second.first != signature) {
      // Box filter: every frame pixel whose centre falls inside a (rotated)
      // cell contributes to its average; outside the frame counts as black;
      // cells smaller than a pixel use their nearest pixel.
      Geometry geo;
      const int cols = static_cast<int>(field(fixture, "columns")), rows = static_cast<int>(field(fixture, "rows")), cells = cols * rows;
      const double x = field(rect, "x"), y = field(rect, "y"), w = field(rect, "width"), h = field(rect, "height");
      const double cx = x + w / 2, cy = y + h / 2, angle = field(fixture, "rotation") * 3.14159265358979323846 / 180;
      const double c = std::cos(angle), s = std::sin(angle);
      const int fw = frame.width, fh = frame.height;
      const double sx = fw / frame.rw, sy = fh / frame.rh;
      double minX = INFINITY, minY = INFINITY, maxX = -INFINITY, maxY = -INFINITY;
      for (const auto& [px, py] : corners(fixture)) {
        const double bx = (px - frame.rx) * sx, by = (py - frame.ry) * sy;
        minX = std::min(minX, bx); maxX = std::max(maxX, bx); minY = std::min(minY, by); maxY = std::max(maxY, by);
      }
      const double x0 = std::floor(minX), x1 = std::ceil(maxX), y0 = std::floor(minY), y1 = std::ceil(maxY);
      const double area = (x1 - x0) * (y1 - y0);
      const double step = area > kSamplesPerFixture ? std::ceil(std::sqrt(area / kSamplesPerFixture)) : 1;
      std::vector<double> totals(static_cast<std::size_t>(cells), 0);
      std::vector<std::int32_t> cellOf, indexOf;
      auto add = [&](int cell, double tx, double ty) {
        totals[static_cast<std::size_t>(cell)]++;
        if (tx >= 0 && tx < fw && ty >= 0 && ty < fh) {
          cellOf.push_back(cell);
          indexOf.push_back(static_cast<std::int32_t>(((frame.flipY ? fh - 1 - ty : ty) * fw + tx) * 4));
        }
      };
      for (double ty = y0; ty < y1; ty += step) {
        const double dy = frame.ry + (ty + 0.5) / sy - cy;
        for (double tx = x0; tx < x1; tx += step) {
          const double dx = frame.rx + (tx + 0.5) / sx - cx;
          const double u = (dx * c + dy * s) / w + 0.5, v = (dy * c - dx * s) / h + 0.5;
          if (u < 0 || u >= 1 || v < 0 || v >= 1) continue;
          add(std::min(rows - 1, static_cast<int>(std::floor(v * rows))) * cols + std::min(cols - 1, static_cast<int>(std::floor(u * cols))), tx, ty);
        }
      }
      for (int cell = 0; cell < cells; ++cell) {
        if (totals[static_cast<std::size_t>(cell)]) continue;
        const double lx = ((cell % cols + 0.5) / cols - 0.5) * w, ly = ((std::floor(static_cast<double>(cell) / cols) + 0.5) / rows - 0.5) * h;
        add(cell, std::floor((cx + lx * c - ly * s - frame.rx) * sx), std::floor((cy + lx * s + ly * c - frame.ry) * sy));
      }
      geo.cells = cells;
      geo.offsets.assign(static_cast<std::size_t>(cells) + 1, 0);
      for (std::int32_t cell : cellOf) geo.offsets[static_cast<std::size_t>(cell) + 1]++;
      for (int i = 0; i < cells; ++i) geo.offsets[static_cast<std::size_t>(i) + 1] += geo.offsets[static_cast<std::size_t>(i)];
      geo.indices.assign(cellOf.size(), 0);
      std::vector<std::int32_t> cursor(geo.offsets.begin(), geo.offsets.end() - 1);
      for (std::size_t k = 0; k < cellOf.size(); ++k) geo.indices[static_cast<std::size_t>(cursor[static_cast<std::size_t>(cellOf[k])]++)] = indexOf[k];
      geo.inverse.resize(static_cast<std::size_t>(cells));
      for (int i = 0; i < cells; ++i) geo.inverse[static_cast<std::size_t>(i)] = 1 / totals[static_cast<std::size_t>(i)];
      // DMX pixel order -> cell, after zig-zag and Pacman flips.
      const std::string order = text(fixture, "order");
      geo.order.resize(static_cast<std::size_t>(cells));
      for (int i = 0; i < cells; ++i) {
        int col, row;
        if (order == "column-major") { col = i / rows; row = i % rows; }
        else if (order == "column-snake") { col = i / rows; row = (col & 1) ? rows - 1 - i % rows : i % rows; }
        else if (order == "snake") { row = i / cols; col = (row & 1) ? cols - 1 - i % cols : i % cols; }
        else { row = i / cols; col = i % cols; }
        if (flag(fixture, "flipH")) col = cols - 1 - col;
        if (flag(fixture, "flipV")) row = rows - 1 - row;
        geo.order[static_cast<std::size_t>(i)] = row * cols + col;
      }
      cached = geometry_.insert_or_assign(id, std::pair{signature, std::move(geo)}).first;
      stats_.builds++;
    }
    seen.insert(id);
    Item item;
    item.geo = &cached->second.second;
    item.comps = layoutCodes(text(fixture, "channels"));
    const Span span = fixtureSpan(lumiverse, fixture);
    item.start = span.start;
    std::vector<int> spanned;
    for (int u = span.first; u <= span.last; ++u) {
      spanned.push_back(u);
      if (std::find(universes.begin(), universes.end(), u) == universes.end()) universes.push_back(u);
      if (std::none_of(outputs_.begin(), outputs_.end(), [&](const auto& output) { return output.first == u; })) outputs_.push_back({u, {}});
    }
    const bool dimmed = std::find(item.comps.begin(), item.comps.end(), D) != item.comps.end();
    const double gain = field(fixture, "brightness") * field(lumiverse, "brightness");
    item.lut = buildLut(field(fixture, "gamma"), dimmed ? 1 : gain, field(fixture, "blackLevel"));
    item.dimmer = static_cast<int>(jsRound(255 * gain));
    item.whiteMode = text(fixture, "whiteMode");
    item.needsW = std::find(item.comps.begin(), item.comps.end(), W) != item.comps.end();
    item.needsA = std::find(item.comps.begin(), item.comps.end(), A) != item.comps.end();
    items.emplace_back(std::move(item), std::move(spanned));
  }
  for (auto entry = geometry_.begin(); entry != geometry_.end();) entry = seen.count(entry->first) ? std::next(entry) : geometry_.erase(entry);
  outputs_.erase(std::remove_if(outputs_.begin(), outputs_.end(), [&](const auto& output) { return std::find(universes.begin(), universes.end(), output.first) == universes.end(); }), outputs_.end());
  plan_.clear();
  for (auto& [item, spanned] : items) {
    for (int u : spanned)
      for (std::size_t i = 0; i < outputs_.size(); ++i) if (outputs_[i].first == u) item.buffers.push_back(i);
    plan_.push_back(std::move(item));
  }
  planned_ = true;
  stats_.plans++;
}

void DmxSampler::write(const Item& item, const std::uint8_t* pixels) {
  const Geometry& geo = *item.geo;
  const bool whiteOn = item.whiteMode != "off", extract = item.whiteMode == "extract";
  int channel = item.start;
  for (int i = 0; i < geo.cells; ++i) {
    const auto cell = static_cast<std::size_t>(geo.order[static_cast<std::size_t>(i)]);
    double r = 0, g = 0, b = 0;
    for (std::int32_t k = geo.offsets[cell], end = geo.offsets[cell + 1]; k < end; ++k) {
      const std::size_t p = static_cast<std::size_t>(geo.indices[static_cast<std::size_t>(k)]);
      r += pixels[p];
      g += pixels[p + 1];
      b += pixels[p + 2];
    }
    const double scale = geo.inverse[cell];
    r *= scale; g *= scale; b *= scale;
    double white = 0, amber = 0;
    if (item.needsW && whiteOn) { white = std::min({r, g, b}); if (extract) { r -= white; g -= white; b -= white; } }
    if (item.needsA && whiteOn) { amber = std::min(r, g / 0.75); if (extract) { r -= amber; g -= 0.75 * amber; } }  // amber ~ (255,191,0)
    auto index = [](double value) { return static_cast<std::size_t>(std::clamp(static_cast<int>(value + 0.5), 0, 255)); };
    for (int component : item.comps) {
      std::uint8_t value;
      switch (component) {
        case R: value = item.lut[index(r)]; break;
        case G: value = item.lut[index(g)]; break;
        case B: value = item.lut[index(b)]; break;
        case W: value = item.lut[index(white)]; break;
        case A: value = item.lut[index(amber)]; break;
        case D: value = static_cast<std::uint8_t>(item.dimmer); break;
        default: value = item.lut[std::min<std::size_t>(255, static_cast<std::size_t>(std::max(0, static_cast<int>(0.2126 * r + 0.7152 * g + 0.0722 * b + 0.5))))];
      }
      outputs_[item.buffers[static_cast<std::size_t>(channel >> 9)]].second[static_cast<std::size_t>(channel & 511)] = value;
      channel++;
    }
  }
}

const std::vector<std::pair<int, std::array<std::uint8_t, 512>>>& DmxSampler::sample(const std::uint8_t* pixels, std::size_t length, int width, int height, const Value& config,
                                                                                     bool configChanged, bool flipY, const std::optional<DmxRegion>& region) {
  if (width < 1 || height < 1 || width > 16384 || height > 16384) throw std::out_of_range("Invalid DMX sample frame size.");
  if (!pixels || length < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) throw std::domain_error("DMX sampling needs RGBA bytes for the whole frame.");
  Frame frame{width, height, flipY, 0, 0, static_cast<double>(width), static_cast<double>(height)};
  if (region) {
    frame.rx = region->x; frame.ry = region->y; frame.rw = region->width; frame.rh = region->height;
    if (!std::isfinite(frame.rx) || !std::isfinite(frame.ry) || !std::isfinite(frame.rw) || !std::isfinite(frame.rh) || frame.rw <= 0 || frame.rh <= 0)
      throw std::out_of_range("Invalid DMX sample region.");
  }
  if (!frame_ || !(*frame_ == frame)) {
    frame_ = frame;
    planned_ = false;
  }
  if (configChanged || !planned_) buildPlan(config);
  for (auto& output : outputs_) output.second.fill(0);
  for (const Item& item : plan_) write(item, pixels);
  stats_.frames++;
  return outputs_;
}

std::optional<double> dmxInputToValue(const std::uint8_t* data, std::size_t length, double channel, bool fine, bool invert, double offset) {
  if (!data || channel != std::floor(channel) || offset != std::floor(offset) || !std::isfinite(channel) || !std::isfinite(offset)) return std::nullopt;
  const long long index = static_cast<long long>(channel) - 1 + static_cast<long long>(offset), limit = static_cast<long long>(std::min<std::size_t>(512, length));
  if (channel < 1 || index < 0 || index + (fine ? 1 : 0) >= limit) return std::nullopt;
  const double value = fine ? (data[index] * 256 + data[index + 1]) / 65535.0 : data[index] / 255.0;
  return invert ? 1 - value : value;
}

std::optional<int> dmxValueToIndex(double byte, double count) {
  if (!std::isfinite(count) || count != std::floor(count) || count < 1 || !std::isfinite(byte)) return std::nullopt;
  return static_cast<int>(std::min(count - 1, std::floor(std::min(255.0, std::max(0.0, byte)) * count / 256)));
}

std::optional<int> artnetPortAddress(double net, double subnet, double universe) {
  auto ok = [](double value, double max) { return std::isfinite(value) && value == std::floor(value) && value >= 0 && value <= max; };
  if (!ok(net, 127) || !ok(subnet, 15) || !ok(universe, 15)) return std::nullopt;
  return static_cast<int>(net) << 8 | static_cast<int>(subnet) << 4 | static_cast<int>(universe);
}

}  // namespace prism::output
