#include "output/output_model.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <regex>
#include <set>
#include <vector>

namespace prism::output {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr int kScreens = 16, kSlices = 256, kMasks = 32, kPoints = 64, kWarpPoints = 16, kDimension = 16384;
constexpr double kCoordinate = 65536;
const std::vector<std::string> kWarpModes{"none", "perspective", "grid", "bezier"}, kBlendModes{"normal", "add"}, kPointModes{"linear", "bezier"};

double jsRound(double value) { return std::floor(value + 0.5); }
bool record(const Value* value) { return value && value->isObject(); }
const Value* member(const Value* value, std::string_view key) { return value ? value->find(key) : nullptr; }
const Value* member(const Value& value, std::string_view key) { return value.find(key); }
double number(const Value* value, double fallback, double min, double max) {
  return value && value->isNumber() && std::isfinite(value->asNumber()) ? std::min(max, std::max(min, value->asNumber())) : fallback;
}
double integer(const Value* value, double fallback, double min, double max) { return jsRound(number(value, fallback, min, max)); }
std::string choice(const Value* value, const std::vector<std::string>& values, const std::string& fallback) {
  return value && value->isString() && std::find(values.begin(), values.end(), value->asString()) != values.end() ? value->asString() : fallback;
}
// String.prototype.slice(0, max): counted in UTF-16 code units.
std::string sliceUtf16(const std::string& text, std::size_t max) {
  std::size_t units = 0, i = 0;
  while (i < text.size()) {
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    const std::size_t length = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    const std::size_t width = length == 4 ? 2 : 1;
    if (units + width > max) break;
    units += width;
    i += length;
  }
  return text.substr(0, std::min(i, text.size()));
}
std::string string(const Value* value, const std::string& fallback = "", std::size_t max = 256) {
  return value && value->isString() ? sliceUtf16(value->asString(), max) : fallback;
}
bool boolean(const Value* value, bool fallback = false) { return value && value->isBool() ? value->asBool() : fallback; }
bool validId(const Value* value) {
  static const std::regex pattern("^[a-zA-Z0-9_-]{1,100}$");
  if (!value || !value->isString()) return false;
  const std::string& id = value->asString();
  return std::regex_match(id, pattern) && id != "__proto__" && id != "constructor" && id != "prototype";
}
std::string safeId(const Value* value, const std::string& prefix) { return validId(value) ? value->asString() : uid(prefix); }
double coord(const Value* value, double fallback) { return number(value, fallback, -kCoordinate, kCoordinate); }

std::string formatNumber(double value) {
  if (value == std::floor(value) && std::abs(value) < 1e15) return std::to_string(static_cast<long long>(value));
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%g", value);
  return buffer;
}

// array(): absent stays absent (nullptr), a non-array throws, too long throws.
const Array* array(const Value* value, const std::string& label, std::size_t max) {
  if (!value || value->isNull()) return nullptr;
  if (!value->isArray()) throw ModelError("TypeError", label + " must be an array.");
  if (value->asArray().size() > max) throw ModelError("RangeError", label + " exceeds the limit of " + std::to_string(max) + ".");
  return &value->asArray();
}

struct Context {
  double compositionWidth, compositionHeight, screenWidth, screenHeight;
};
Context context(const Value* ctx) {
  Context c{};
  c.compositionWidth = integer(member(ctx, "compositionWidth"), 1920, 1, kDimension);
  c.compositionHeight = integer(member(ctx, "compositionHeight"), 1080, 1, kDimension);
  c.screenWidth = integer(member(ctx, "screenWidth"), c.compositionWidth, 1, kDimension);
  c.screenHeight = integer(member(ctx, "screenHeight"), c.compositionHeight, 1, kDimension);
  return c;
}

Value point(double x, double y) { return Object{{"x", x}, {"y", y}}; }
Value point(const Value* raw, double fx = 0, double fy = 0) {
  return record(raw) ? point(coord(member(raw, "x"), fx), coord(member(raw, "y"), fy)) : point(fx, fy);
}
// Missing or non-numeric fields read as NaN, like undefined arithmetic in JavaScript.
double field(const Value& v, const char* key) { const Value* f = v.find(key); return f && f->isNumber() ? f->asNumber() : NAN; }
double px(const Value& p) { return field(p, "x"); }
double py(const Value& p) { return field(p, "y"); }
// Bezier path points carry in/out handle offsets relative to the point.
Value pathPoint(const Value& raw, bool bezier) {
  Value result = point(&raw);
  if (bezier && raw.isObject()) {
    Object out = result.asObject();
    for (const char* key : {"in", "out"}) if (const Value* handle = raw.find(key); record(handle)) out[key] = point(handle);
    result = out;
  }
  return result;
}
Array pointList(const Value* raw, const std::string& label, std::size_t min, const Array& fallback, bool bezier = false) {
  const Array* list = array(raw, label, kPoints);
  if (!list) return fallback;
  Array result;
  for (const Value& item : *list) if (item.isObject()) result.push_back(pathPoint(item, bezier));
  return result.size() >= min ? result : fallback;
}
Value rect(const Value* raw, double fx, double fy, double fw, double fh) {
  const Value* r = record(raw) ? raw : nullptr;
  return Object{{"x", coord(member(r, "x"), fx)}, {"y", coord(member(r, "y"), fy)}, {"width", number(member(r, "width"), fw, 1, kCoordinate)}, {"height", number(member(r, "height"), fh, 1, kCoordinate)}};
}
Array rectCornersOf(double x, double y, double w, double h) { return {point(x, y), point(x + w, y), point(x + w, y + h), point(x, y + h)}; }
Value boundsOfPoints(const Array& points) {
  if (points.empty()) return Object{{"x", 0}, {"y", 0}, {"width", 1}, {"height", 1}};
  double minX = INFINITY, minY = INFINITY, maxX = -INFINITY, maxY = -INFINITY;
  for (const Value& p : points) { minX = std::min(minX, px(p)); minY = std::min(minY, py(p)); maxX = std::max(maxX, px(p)); maxY = std::max(maxY, py(p)); }
  return Object{{"x", minX}, {"y", minY}, {"width", std::max(1.0, maxX - minX)}, {"height", std::max(1.0, maxY - minY)}};
}
Array cornersOfRect(const Value& r) { return rectCornersOf(field(r, "x"), field(r, "y"), field(r, "width"), field(r, "height")); }
Array scalePoints(const Array& points, double sx, double sy) {
  Array out;
  for (const Value& p : points) out.push_back(point(px(p) * sx, py(p) * sy));
  return out;
}
void colour(const Value& raw, Object& target) {
  target["opacity"] = number(raw.find("opacity"), 1, 0, 1);
  target["brightness"] = number(raw.find("brightness"), 0, -1, 1);
  target["contrast"] = number(raw.find("contrast"), 0, -1, 1);
  for (const char* key : {"red", "green", "blue"}) target[key] = number(raw.find(key), 0, -1, 1);
}
Array identityPoints(int cols, int rows) {
  Array points;
  for (int j = 0; j < rows; ++j)
    for (int i = 0; i < cols; ++i) points.push_back(point(static_cast<double>(i) / (cols - 1), static_cast<double>(j) / (rows - 1)));
  return points;
}

Value softEdge(const Value* raw) {
  const Value* r = record(raw) ? raw : nullptr;
  return Object{{"left", number(member(r, "left"), 0, 0, 1)}, {"right", number(member(r, "right"), 0, 0, 1)}, {"top", number(member(r, "top"), 0, 0, 1)},
                {"bottom", number(member(r, "bottom"), 0, 0, 1)}, {"gamma", number(member(r, "gamma"), 1, 0.1, 4)}, {"power", number(member(r, "power"), 2, 0.1, 8)},
                {"luminance", number(member(r, "luminance"), 0.5, 0, 1)}};
}

Value sliceMask(const Value* raw) {
  const Value* r = record(raw) ? raw : nullptr;
  const std::string mode = choice(member(r, "mode"), kPointModes, "linear");
  const Array points = pointList(member(r, "points"), "Slice mask points", 3, {}, mode == "bezier");
  return Object{{"enabled", boolean(member(r, "enabled")) && points.size() >= 3}, {"invert", boolean(member(r, "invert"))}, {"mode", mode}, {"points", points}};
}

Value normalizeSlice(const Value& raw, std::size_t index, const Context& ctx, const std::string& id) {
  if (!raw.isObject()) throw ModelError("TypeError", "Slice " + std::to_string(index + 1) + " is invalid.");
  const double cw = ctx.compositionWidth, ch = ctx.compositionHeight, sw = ctx.screenWidth, sh = ctx.screenHeight;
  const Value* typeValue = raw.find("type");
  const std::string type = typeValue && typeValue->isString() && typeValue->asString() == "polygon" ? "polygon" : "slice";
  const Value* rawInput = record(raw.find("input")) ? raw.find("input") : nullptr;
  const Value* rawOutput = record(raw.find("output")) ? raw.find("output") : nullptr;
  const double sx = sw / cw, sy = sh / ch;
  static const std::regex sourcePattern("^(composition|(layer|group|screen):[a-zA-Z0-9_-]{1,100})$");
  const Value* sourceValue = member(rawInput, "source");
  const std::string source = sourceValue && sourceValue->isString() && std::regex_match(sourceValue->asString(), sourcePattern) ? sourceValue->asString() : "composition";
  Object input{{"source", source}, {"rect", nullptr}, {"rotation", 0}, {"flipH", boolean(member(rawInput, "flipH"))}, {"flipV", boolean(member(rawInput, "flipV"))}};
  Object output;
  if (type == "polygon") {
    const Array fallback{point(cw / 2, ch * 0.2), point(cw * 0.8, ch * 0.8), point(cw * 0.2, ch * 0.8)};
    const Array points = pointList(member(rawInput, "points"), "Polygon points", 3, fallback);
    input["points"] = points;
    input["rect"] = boundsOfPoints(points);
    const Array* outPoints = array(member(rawOutput, "points"), "Polygon output points", kPoints);
    Array mapped;
    if (outPoints && outPoints->size() == points.size() && std::all_of(outPoints->begin(), outPoints->end(), [](const Value& p) { return p.isObject(); })) {
      for (std::size_t i = 0; i < outPoints->size(); ++i) mapped.push_back(point(&(*outPoints)[i], px(points[i]) * sx, py(points[i]) * sy));
    } else {
      mapped = scalePoints(points, sx, sy);
    }
    output["points"] = mapped;
    output["corners"] = cornersOfRect(boundsOfPoints(mapped));
    output["warp"] = Object{{"mode", "none"}, {"cols", 2}, {"rows", 2}, {"points", identityPoints(2, 2)}};
  } else {
    const Value inputRect = rect(member(rawInput, "rect"), 0, 0, cw, ch);
    input["rect"] = inputRect;
    input["rotation"] = number(member(rawInput, "rotation"), 0, -36000, 36000);
    const Array* corners = array(member(rawOutput, "corners"), "Output corners", 4);
    const Array fallback = scalePoints(cornersOfRect(inputRect), sx, sy);
    if (corners && corners->size() == 4) {
      Array mapped;
      for (std::size_t i = 0; i < 4; ++i) mapped.push_back(point(&(*corners)[i], px(fallback[i]), py(fallback[i])));
      output["corners"] = mapped;
    } else {
      output["corners"] = fallback;
    }
    output["warp"] = normalizeWarp(rawOutput && rawOutput->find("warp") ? *rawOutput->find("warp") : Value());
  }
  Object slice{{"id", id},
               {"name", string(raw.find("name"), (type == "polygon" ? "Polygon " : "Slice ") + std::to_string(index + 1), 128)},
               {"enabled", boolean(raw.find("enabled"), true)},
               {"solo", boolean(raw.find("solo"))},
               {"bypass", boolean(raw.find("bypass"))},
               {"type", type},
               {"input", input},
               {"output", output},
               {"mask", sliceMask(raw.find("mask"))},
               {"softEdge", softEdge(raw.find("softEdge"))},
               {"blendMode", choice(raw.find("blendMode"), kBlendModes, "normal")},
               {"isKey", boolean(raw.find("isKey"))},
               {"blackBg", boolean(raw.find("blackBg"))}};
  colour(raw, slice);
  return slice;
}

Value outputMask(const Value& raw, std::size_t index, const std::string& id) {
  if (!raw.isObject()) throw ModelError("TypeError", "Mask " + std::to_string(index + 1) + " is invalid.");
  const std::string mode = choice(raw.find("mode"), kPointModes, "linear");
  const Array points = pointList(raw.find("points"), "Mask points", 3, {}, mode == "bezier");
  if (points.size() < 3) throw ModelError("TypeError", "Mask " + std::to_string(index + 1) + " needs at least three points.");
  return Object{{"id", id}, {"name", string(raw.find("name"), "Mask " + std::to_string(index + 1), 128)}, {"enabled", boolean(raw.find("enabled"), true)},
                {"invert", boolean(raw.find("invert"))}, {"mode", mode}, {"points", points}};
}

using Unique = std::function<std::string(const Value* value, const std::string& prefix)>;

Value normalizeScreen(const Value& raw, std::size_t index, const Context& ctx, const Unique& unique) {
  if (!raw.isObject()) throw ModelError("TypeError", "Screen " + std::to_string(index + 1) + " is invalid.");
  const Value* device = record(raw.find("device")) ? raw.find("device") : nullptr;
  const double width = integer(member(device, "width"), ctx.compositionWidth, 1, kDimension);
  const double height = integer(member(device, "height"), ctx.compositionHeight, 1, kDimension);
  const Value* deviceType = member(device, "type");
  const std::string type = deviceType && deviceType->isString() ? deviceType->asString() : "";
  const std::string displayId = type == "display" ? string(member(device, "displayId"), "", 256) : "";
  const std::string name = string(raw.find("name"), "Screen " + std::to_string(index + 1), 128);
  Object screen{{"id", unique(raw.find("id"), "screen")}, {"name", name}, {"enabled", boolean(raw.find("enabled"), true)}, {"folded", boolean(raw.find("folded"))}};
  if (!displayId.empty()) {
    screen["device"] = Object{{"type", "display"}, {"displayId", displayId}, {"width", width}, {"height", height}};
  } else if (type == "spout" || type == "ndi") {
    // Spout and NDI devices send the screen to other applications under a sender name.
    std::string sender = string(member(device, "name"), name, 128);
    if (sender.empty()) sender = name;
    screen["device"] = Object{{"type", type}, {"name", sender}, {"width", width}, {"height", height}};
  } else {
    screen["device"] = Object{{"type", "virtual"}, {"width", width}, {"height", height}};
  }
  screen["delay"] = number(raw.find("delay"), 0, 0, 100);
  screen["blackLevel"] = number(raw.find("blackLevel"), 0, 0, 1);
  colour(raw, screen);
  Context sliceCtx = ctx;
  sliceCtx.screenWidth = width;
  sliceCtx.screenHeight = height;
  Array slices, masks;
  if (const Array* list = array(raw.find("slices"), "Slices", kSlices))
    for (std::size_t i = 0; i < list->size(); ++i) {
      const Value& item = (*list)[i];
      const std::string id = unique(item.isObject() ? item.find("id") : nullptr, "slice");
      slices.push_back(normalizeSlice(item, i, sliceCtx, id));
    }
  if (const Array* list = array(raw.find("masks"), "Masks", kMasks))
    for (std::size_t i = 0; i < list->size(); ++i) {
      const Value& item = (*list)[i];
      const std::string id = unique(item.isObject() ? item.find("id") : nullptr, "mask");
      masks.push_back(outputMask(item, i, id));
    }
  screen["slices"] = slices;
  screen["masks"] = masks;
  return screen;
}

Object merged(const Value& base, Object extra) {
  Object out = base.isObject() ? base.asObject() : Object{};
  for (auto& [key, value] : extra) out[key] = std::move(value);
  return out;
}
const Value& orEmpty(const Value& value) {
  static const Value empty = Object{};
  return value.isObject() ? value : empty;
}
}  // namespace

std::string uid(const std::string& prefix) {
  static thread_local std::mt19937_64 random{std::random_device{}()};
  std::uniform_int_distribution<unsigned> byte(0, 255);
  unsigned char bytes[16];
  for (auto& b : bytes) b = static_cast<unsigned char>(byte(random));
  bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0F) | 0x40);
  bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3F) | 0x80);
  char text[37];
  std::snprintf(text, sizeof text, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
                bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
  return prefix + "-" + text;
}

Value outputConstants() {
  auto list = [](const std::vector<std::string>& values) { Array out; for (const auto& v : values) out.push_back(v); return out; };
  return Object{{"OUTPUT_LIMITS", Object{{"screens", kScreens}, {"slices", kSlices}, {"masks", kMasks}, {"points", kPoints}, {"warpPoints", kWarpPoints}, {"dimension", kDimension}, {"coordinate", kCoordinate}}},
                {"WARP_MODES", list(kWarpModes)}, {"BLEND_MODES", list(kBlendModes)}, {"POINT_MODES", list(kPointModes)}};
}

Value identityWarpPoints(int cols, int rows) { return identityPoints(cols, rows); }

// Warp points live in the unit square spanned by the perspective corners.
Value normalizeWarp(const Value& raw) {
  const Value* r = raw.isObject() ? &raw : nullptr;
  const Value* modeValue = member(r, "mode");
  const std::string mode = modeValue && modeValue->isString() && modeValue->asString() == "linear" ? "grid" : choice(modeValue, kWarpModes, "none");
  const int cols = static_cast<int>(integer(member(r, "cols"), 2, 2, kWarpPoints));
  const int rows = static_cast<int>(integer(member(r, "rows"), 2, 2, kWarpPoints));
  const Array* list = array(member(r, "points"), "Warp points", static_cast<std::size_t>(kWarpPoints * kWarpPoints));
  Array points;
  if (list && list->size() == static_cast<std::size_t>(cols * rows) && std::all_of(list->begin(), list->end(), [](const Value& p) { return p.isObject(); })) {
    for (std::size_t index = 0; index < list->size(); ++index) {
      const Value& p = (*list)[index];
      const double fx = static_cast<double>(index % static_cast<std::size_t>(cols)) / (cols - 1), fy = std::floor(static_cast<double>(index) / cols) / (rows - 1);
      Object result{{"x", number(p.find("x"), fx, -4, 5)}, {"y", number(p.find("y"), fy, -4, 5)}};
      if (mode == "bezier")
        for (const char* key : {"hu", "hv"})
          if (const Value* handle = p.find(key); record(handle)) result[key] = Object{{"x", number(handle->find("x"), 0, -4, 4)}, {"y", number(handle->find("y"), 0, -4, 4)}};
      points.push_back(result);
    }
  } else {
    points = identityPoints(cols, rows);
  }
  return Object{{"mode", mode}, {"cols", cols}, {"rows", rows}, {"points", points}};
}

// An allow-listed copy: unknown fields never survive, numbers are clamped and
// counts are capped. Structural problems throw like validateProject().
Value normalizeOutputConfig(const Value& input, const Value& options) {
  const Context ctx = context(&options);
  if (input.isNull()) return createOutputConfig(options);
  if (!input.isObject()) throw ModelError("TypeError", "The output configuration must be an object.");
  if (const Value* version = input.find("version"); version && !(version->isNumber() && version->asNumber() == 1))
    throw ModelError("TypeError", "Unsupported output configuration version. Expected version 1.");
  std::set<std::string> used;
  const Unique unique = [&used](const Value* value, const std::string& prefix) {
    const std::string id = safeId(value, prefix);
    if (used.count(id)) throw ModelError("TypeError", "Duplicate " + prefix + " identifier: " + id);
    used.insert(id);
    return id;
  };
  Array screens;
  if (const Array* raw = array(input.find("screens"), "Screens", kScreens)) {
    for (std::size_t i = 0; i < raw->size(); ++i) screens.push_back(normalizeScreen((*raw)[i], i, ctx, unique));
  } else {
    screens.push_back(screenFromComposition(ctx.compositionWidth, ctx.compositionHeight));
  }
  // Every physical output drives one screen only; later claims fall back to virtual.
  std::set<std::string> claimed;
  for (Value& screen : screens) {
    Object object = screen.asObject();
    const Value& device = object["device"];
    if (device.find("type")->asString() != "display") continue;
    const std::string displayId = device.find("displayId")->asString();
    if (claimed.count(displayId)) {
      object["device"] = Object{{"type", "virtual"}, {"width", *device.find("width")}, {"height", *device.find("height")}};
      screen = object;
    } else {
      claimed.insert(displayId);
    }
  }
  Object config{{"version", 1}, {"screens", screens}};
  if (const Value* preset = input.find("preset"); preset && preset->isString() && !preset->asString().empty()) config["preset"] = string(preset, "", 128);
  return config;
}

Value createSlice(const Value& options, const Value& ctx) {
  const Value& o = orEmpty(options);
  return normalizeSlice(merged(o, {{"type", "slice"}}), 0, context(&ctx), safeId(o.find("id"), "slice"));
}

Value createPolygonSlice(const Value& options, const Value& ctx) {
  const Value& o = orEmpty(options);
  Object raw{{"name", "Polygon"}};
  for (const auto& [key, value] : o.asObject()) raw[key] = value;
  raw["type"] = "polygon";
  return normalizeSlice(raw, 0, context(&ctx), safeId(o.find("id"), "slice"));
}

// Preset shapes: rect, ellipse (four bezier points) and triangle.
Value shapePoints(const Value& shapeValue, const Value& bounds) {
  const std::string shape = shapeValue.isString() ? shapeValue.asString() : "rect";
  auto field = [&](const char* key, double fallback) { const Value* v = bounds.find(key); return v && v->isNumber() ? v->asNumber() : fallback; };
  const double x = field("x", 0), y = field("y", 0), width = field("width", 100), height = field("height", 100);
  const double cx = x + width / 2, cy = y + height / 2;
  if (shape == "triangle") return Array{point(cx, y), point(x + width, y + height), point(x, y + height)};
  if (shape == "ellipse") {
    const double k = 0.5522847498, rx = width / 2, ry = height / 2;
    auto handle = [&](double px0, double py0, Value in, Value out) { return Object{{"x", px0}, {"y", py0}, {"in", in}, {"out", out}}; };
    return Array{handle(cx, y, point(-k * rx, 0), point(k * rx, 0)), handle(x + width, cy, point(0.0, -k * ry), point(0.0, k * ry)),
                 handle(cx, y + height, point(k * rx, 0), point(-k * rx, 0)), handle(x, cy, point(0.0, k * ry), point(0.0, -k * ry))};
  }
  return rectCornersOf(x, y, width, height);
}

Value createMask(const Value& options, const Value& ctx) {
  const Context c = context(&ctx);
  const Value& o = orEmpty(options);
  const Value* shapeValue = o.find("shape");
  const std::string shape = shapeValue && shapeValue->isString() && !shapeValue->asString().empty() ? shapeValue->asString() : "rect";
  const Value bounds = record(o.find("rect")) ? *o.find("rect") : Value(Object{{"x", c.screenWidth * 0.25}, {"y", c.screenHeight * 0.25}, {"width", c.screenWidth / 2}, {"height", c.screenHeight / 2}});
  Object raw{{"mode", shape == "ellipse" ? "bezier" : "linear"}, {"points", shapePoints(Value(shape), bounds)}};
  for (const auto& [key, value] : o.asObject()) if (key != "shape" && key != "rect") raw[key] = value;
  return outputMask(raw, 0, safeId(o.find("id"), "mask"));
}

Value createScreen(const Value& options, const Value& ctx) {
  const Context c = context(&ctx);
  const Value& o = orEmpty(options);
  const Value device = record(o.find("device")) ? *o.find("device") : Value(Object{});
  const double width = integer(device.find("width"), c.compositionWidth, 1, kDimension);
  const double height = integer(device.find("height"), c.compositionHeight, 1, kDimension);
  const Value* slicesValue = o.find("slices");
  const Value slices = slicesValue && !slicesValue->isNull() ? *slicesValue : Value(Array{Object{{"name", "Slice 1"}}});
  std::set<std::string> used;
  const Unique unique = [&used](const Value* value, const std::string& prefix) {
    std::string id = safeId(value, prefix);
    while (used.count(id)) id = uid(prefix);
    used.insert(id);
    return id;
  };
  const Object raw = merged(o, {{"id", safeId(o.find("id"), "screen")}, {"device", merged(device, {{"width", width}, {"height", height}})}, {"slices", slices}});
  return normalizeScreen(raw, 0, c, unique);
}

// One virtual screen with one full-frame slice: identical to the plain output.
Value screenFromComposition(const Value& width, const Value& height) {
  return createScreen(Object{{"name", "Screen 1"}}, Object{{"compositionWidth", width.isNull() ? Value(1920) : width}, {"compositionHeight", height.isNull() ? Value(1080) : height}});
}

Value createOutputConfig(const Value& ctx) {
  const Context c = context(&ctx);
  return Object{{"version", 1}, {"screens", Array{screenFromComposition(c.compositionWidth, c.compositionHeight)}}};
}

// Deep copy with a fresh id (Duplicate action).
Value duplicateSlice(const Value& slice, const Value& ctx) {
  Object copy = orEmpty(slice).asObject();
  copy["id"] = uid("slice");
  const Value* name = slice.find("name");
  const std::string base = name && name->isString() ? name->asString() : name && name->isNumber() ? formatNumber(name->asNumber()) : "undefined";
  copy["name"] = sliceUtf16(base + " copy", 128);
  const std::string id = copy["id"].asString();
  return normalizeSlice(copy, 0, context(&ctx), id);
}

Value rectCorners(const Value& r) { return cornersOfRect(r); }
Value boundsOf(const Value& points) { return boundsOfPoints(points.isArray() ? points.asArray() : Array{}); }

}  // namespace prism::output
