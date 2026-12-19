#include "output/mapper.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

#include "media/canvas2d.h"
#include "output/geometry_json.h"

#include <chrono>
#include <ctime>

namespace prism::output {

namespace {
using json::Value;

// The slice shaders of mapper.js. Clip positions come precomputed per vertex
// (the corner pin times the screen's clip transform), so the vertex shader
// has no uniforms; uv is in source pixels and divided here per fragment.
constexpr const char* kSliceVertex = R"(#version 300 es
layout(location = 0) in vec4 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec2 aLocal;
out vec2 vUv;
out vec2 vLocal;
void main() {
  // Homogeneous w makes the rasteriser interpolate perspective-correctly.
  gl_Position = aPos;
  vUv = aUv;
  vLocal = aLocal;
}
)";

constexpr const char* kSliceFragment = R"(#version 300 es
precision highp float;
in vec2 vUv;
in vec2 vLocal;
uniform sampler2D uSource;
uniform sampler2D uMask;
uniform vec2 uSourceSize;
uniform bool uUseMask;
uniform vec4 uEdge;
uniform vec3 uCurve;
uniform vec3 uColor;
uniform vec3 uGain;
uniform int uFlags;
uniform int uSourceFlags;
out vec4 outColor;
float ramp(float x) {
  x = clamp(x, 0.0, 1.0);
  float f = x < 0.5 ? uCurve.z * pow(2.0 * x, uCurve.y) : 1.0 - (1.0 - uCurve.z) * pow(2.0 - 2.0 * x, uCurve.y);
  return pow(clamp(f, 0.0, 1.0), 1.0 / uCurve.x);
}
float edge(float d, float width) { return width <= 0.0 ? 1.0 : ramp(d / width); }
void main() {
  vec2 uv = vUv / uSourceSize;
  // Bottom-up sources (flag 1) flip v; straight-alpha sources (flag 2) premultiply.
  vec4 c = texture(uSource, (uSourceFlags & 1) != 0 ? vec2(uv.x, 1.0 - uv.y) : uv);
  if ((uSourceFlags & 2) != 0) c.rgb *= c.a;
  if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) c = vec4(0.0);
  vec3 rgb = c.a > 0.0 ? c.rgb / c.a : vec3(0.0);
  rgb = clamp(((rgb - 0.5) * (1.0 + uColor.y) + 0.5 + uColor.x) * (1.0 + uGain), 0.0, 1.0);
  float a = c.a;
  if ((uFlags & 1) != 0) { rgb = vec3(a); a = 1.0; }
  if ((uFlags & 2) != 0) { rgb *= a; a = 1.0; } else rgb *= a;
  float k = edge(vLocal.x, uEdge.x) * edge(1.0 - vLocal.x, uEdge.y) * edge(vLocal.y, uEdge.z) * edge(1.0 - vLocal.y, uEdge.w) * uColor.z;
  if (uUseMask) k *= texture(uMask, vLocal).a;
  outColor = vec4(rgb, a) * k;
}
)";

// The screen pass.
constexpr const char* kScreenFragment = R"(#version 300 es
precision highp float;
in vec2 uv;
uniform sampler2D uScene;
uniform sampler2D uMask;
uniform sampler2D uOverlay;
uniform bool uUseMask;
uniform bool uUseOverlay;
uniform bool uLine;
uniform vec4 uColor;
uniform vec3 uGain;
uniform vec2 uSize;
uniform float uTime;
out vec4 outColor;
void main() {
  vec4 scene = texture(uScene, uv);
  vec3 rgb = scene.rgb;
  if (uLine) {
    vec2 px = vec2(uv.x, 1.0 - uv.y) * uSize;
    float phase = fract(uTime * 0.1) * (uSize.x + uSize.y);
    if (abs(px.x + px.y - phase) < 2.5) rgb = vec3(1.0);
  }
  rgb = clamp(((rgb - 0.5) * (1.0 + uColor.y) + 0.5 + uColor.x) * (1.0 + uGain), 0.0, 1.0);
  rgb = uColor.w + (1.0 - uColor.w) * rgb;
  if (uUseMask) rgb *= texture(uMask, uv).a;
  rgb *= uColor.z;
  if (uUseOverlay) { vec4 o = texture(uOverlay, uv); rgb = o.rgb + rgb * (1.0 - o.a); }
  outColor = vec4(rgb, 1.0);
}
)";

const char* const kIdentifyColors[] = {"#ff5a5a", "#4fc3ff", "#84ffd4", "#ffd84f", "#c58cff", "#ff9a4f", "#5affa0", "#ff7ad1"};

// A canvas (premultiplied RGBA, top row first) as a texture uploaded with
// UNPACK_FLIP_Y: row 0 is the bottom.
std::unique_ptr<gpu::Texture> flippedTexture(gpu::Device& device, media::Canvas2D& canvas) {
  const std::vector<std::uint8_t> pixels = canvas.pixels();
  const std::size_t row = static_cast<std::size_t>(canvas.width()) * 4;
  std::vector<std::uint8_t> flipped(pixels.size());
  for (std::uint32_t y = 0; y < canvas.height(); ++y) std::copy_n(pixels.data() + row * (canvas.height() - 1 - y), row, flipped.data() + row * y);
  return device.createTexture(canvas.width(), canvas.height(), flipped.data());
}

std::string localTime() {
  const std::time_t now = std::time(nullptr);
  std::tm parts{};
#ifdef _WIN32
  localtime_s(&parts, &now);
#else
  localtime_r(&now, &parts);
#endif
  char text[16];
  std::strftime(text, sizeof text, "%H:%M:%S", &parts);
  return text;
}

constexpr std::size_t kMaxDelaySlots = 8;

double number(const Value* value, double fallback) { return value && value->isNumber() && std::isfinite(value->asNumber()) ? value->asNumber() : fallback; }
bool isTrue(const Value* value) { return value && value->isBool() && value->asBool(); }
bool isFalse(const Value* value) { return value && value->isBool() && !value->asBool(); }
std::string text(const Value* value) { return value && value->isString() ? value->asString() : ""; }
const Value* member(const Value& value, const char* key) { return value.find(key); }

// Polygon coverage on a w x h grid (canvas fill: nonzero winding), 4 x 4
// samples per pixel standing in for the canvas's anti-aliasing.
std::vector<float> coverage(const std::vector<Point>& polygon, int w, int h) {
  std::vector<float> out(static_cast<std::size_t>(w) * h, 0);
  if (polygon.size() < 3) return out;
  constexpr int kSamples = 4;
  std::vector<std::pair<double, int>> crossings;
  for (int y = 0; y < h; ++y) {
    for (int sy = 0; sy < kSamples; ++sy) {
      const double py = y + (sy + 0.5) / kSamples;
      crossings.clear();
      for (std::size_t i = 0; i < polygon.size(); ++i) {
        const Point& a = polygon[i];
        const Point& b = polygon[(i + 1) % polygon.size()];
        if ((a.y <= py) == (b.y <= py)) continue;
        crossings.emplace_back(a.x + (py - a.y) * (b.x - a.x) / (b.y - a.y), b.y > a.y ? 1 : -1);
      }
      std::sort(crossings.begin(), crossings.end());
      int winding = 0;
      for (std::size_t k = 0; k + 1 < crossings.size(); ++k) {
        winding += crossings[k].second;
        if (!winding) continue;
        const double from = crossings[k].first, to = crossings[k + 1].first;
        for (int sx = 0; sx < kSamples; ++sx) {
          const double offset = (sx + 0.5) / kSamples;
          const int first = static_cast<int>(std::ceil(from - offset)), last = static_cast<int>(std::ceil(to - offset)) - 1;
          for (int x = std::max(0, first); x <= std::min(w - 1, last); ++x) out[static_cast<std::size_t>(y) * w + x] += 1.0f / (kSamples * kSamples);
        }
      }
    }
  }
  for (float& value : out) value = std::min(1.0f, value);
  return out;
}

// A white RGBA texture whose alpha is `alpha` (rows as given, first row first).
std::unique_ptr<gpu::Texture> alphaTexture(gpu::Device& device, const std::vector<float>& alpha, int w, int h, bool flipRows) {
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(w) * h * 4);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const float a = alpha[static_cast<std::size_t>(flipRows ? h - 1 - y : y) * w + x];
      const auto value = static_cast<std::uint8_t>(std::lround(std::clamp(a, 0.0f, 1.0f) * 255));
      std::uint8_t* p = pixels.data() + (static_cast<std::size_t>(y) * w + x) * 4;
      // Premultiplied like a canvas upload with UNPACK_PREMULTIPLY_ALPHA.
      p[0] = p[1] = p[2] = value;
      p[3] = value;
    }
  return device.createTexture(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), pixels.data());
}
}  // namespace

OutputMapper::OutputMapper(gpu::Device& device, int subdivisions) : device_(device), subdivisions_(subdivisions) {
  over_ = device_.createMeshProgram(kSliceVertex, kSliceFragment, gpu::Filter::Linear, gpu::Blend::Over);
  additive_ = device_.createMeshProgram(kSliceVertex, kSliceFragment, gpu::Filter::Linear, gpu::Blend::Additive);
  screen_ = device_.createProgram(gpu::kFullscreenVertexShader, kScreenFragment);
  const std::uint8_t white[4] = {255, 255, 255, 255};
  white_ = device_.createTexture(1, 1, white);
}

OutputMapper::~OutputMapper() = default;

void OutputMapper::report(const std::string& key) {
  if (reported_.insert(key).second) errors_.push_back(key);
}

std::vector<std::string> OutputMapper::takeErrors() { return std::exchange(errors_, {}); }

void OutputMapper::setSource(const std::string& id, const gpu::Texture* texture, int flags) {
  if (!texture) { removeSource(id); return; }
  Source& source = sources_[id];
  if (source.ring && (source.ring->width != texture->width() || source.ring->height != texture->height())) source.ring.reset();
  source.texture = texture;
  source.flags = flags;
  source.changed = ++generation_;
}

void OutputMapper::removeSource(const std::string& id) { sources_.erase(id); }
void OutputMapper::clearSources() { sources_.clear(); }

std::size_t OutputMapper::ringTextures() const {
  std::size_t count = 0;
  for (const auto& [id, source] : sources_) { (void)id; if (source.ring) count += source.ring->slots.size(); }
  return count;
}

json::Value OutputMapper::rings() const {
  json::Object out;
  for (const auto& [id, source] : sources_)
    if (source.ring) out[id] = json::Object{{"width", static_cast<double>(source.ring->width)}, {"height", static_cast<double>(source.ring->height)}, {"slots", static_cast<double>(source.ring->slots.size())}};
  return out;
}

OutputMapper::Source* OutputMapper::source(const std::string& id, double delayMs, double time) {
  const auto found = sources_.find(id);
  if (found == sources_.end() || !found->second.texture) return nullptr;
  Source& source = found->second;
  if (source.frame == frame_) return &source;
  source.frame = frame_;
  const bool fresh = source.seen != source.changed;
  source.seen = source.changed;
  source.view = delayMs > 0 ? delayed(source, delayMs, time, fresh) : source.texture;
  return &source;
}

// Screen delay: a small ring of recent source frames stamped with the render
// time; the frame closest to time - delay is sampled.
const gpu::Texture* OutputMapper::delayed(Source& source, double delayMs, double time, bool fresh) {
  const double delay = delayMs / 1000;
  const std::uint32_t width = source.texture->width(), height = source.texture->height();
  if (source.ring && (source.ring->width != width || source.ring->height != height || time < source.ring->newest)) source.ring.reset();
  if (!source.ring) { source.ring = std::make_unique<Ring>(); source.ring->width = width; source.ring->height = height; }
  Ring& ring = *source.ring;
  const std::size_t needed = static_cast<std::size_t>(std::ceil(delay / frameTime_ - 1e-6)) + 1;
  const std::size_t capacity = std::min(kMaxDelaySlots, std::max<std::size_t>(2, needed));
  auto oldest = [&] { return std::min_element(ring.slots.begin(), ring.slots.end(), [](const Slot& a, const Slot& b) { return a.time < b.time; }); };
  while (ring.slots.size() > capacity) ring.slots.erase(oldest());
  // At high frame rates the capped ring samples frames further apart so 100 ms stays reachable.
  const double spacing = needed > kMaxDelaySlots ? delay / (kMaxDelaySlots - 1) * 0.999 : 0;
  if (ring.slots.empty() || (fresh && time - ring.newest >= spacing)) {
    Slot* slot;
    if (ring.slots.size() < capacity) {
      ring.slots.push_back({device_.createTexture(width, height), time});
      stats_.allocations++;
      slot = &ring.slots.back();
    } else {
      slot = &*oldest();
    }
    device_.copy(*source.texture, *slot->texture);
    slot->time = time;
    ring.newest = time;
    stats_.copies++;
  }
  const double target = time - delay;
  const Slot* best = &ring.slots[0];
  for (const Slot& slot : ring.slots) {
    const double d = std::abs(slot.time - target), bd = std::abs(best->time - target);
    if (d < bd || (d == bd && slot.time < best->time)) best = &slot;
  }
  return best->texture.get();
}

OutputMapper::Entry& OutputMapper::entry(const Value& sliceValue, std::uint32_t width, std::uint32_t height) {
  const std::string id = text(member(sliceValue, "id"));
  Entry& entry = entries_[id];
  entry.used = frame_;
  const std::string signature = fromjson::signature(sliceValue);
  const std::string clipKey = std::to_string(width) + "x" + std::to_string(height);
  if (entry.signature == signature && entry.clipKey == clipKey && (entry.mesh || !entry.valid)) return entry;
  if (entry.signature != signature) { entry.mask.reset(); entry.maskKey.clear(); }
  entry.signature = signature;
  entry.clipKey = clipKey;
  Slice slice = fromjson::slice(sliceValue);
  entry.geometry = buildSliceMesh(slice, subdivisions_);
  entry.mesh.reset();
  entry.valid = entry.geometry.valid && !entry.geometry.indices.empty();
  if (!entry.valid) return entry;
  // clip = [[sx,0,-1],[0,sy,1],[0,0,1]] * M with sx = 2/width, sy = -2/height.
  const Mat3& m = entry.geometry.matrix;
  const double sx = 2.0 / width, sy = -2.0 / height;
  const double r0[3] = {sx * m[0] - m[6], sx * m[1] - m[7], sx * m[2] - m[8]};
  const double r1[3] = {sy * m[3] + m[6], sy * m[4] + m[7], sy * m[5] + m[8]};
  const double r2[3] = {m[6], m[7], m[8]};
  std::vector<float> vertices;
  vertices.reserve(entry.geometry.vertexCount * 8);
  for (std::size_t i = 0; i < entry.geometry.vertexCount; ++i) {
    // Positions go through float first, as the JavaScript mapper's Float32Array does.
    const double x = static_cast<float>(entry.geometry.positions[i * 2]), y = static_cast<float>(entry.geometry.positions[i * 2 + 1]);
    vertices.insert(vertices.end(), {static_cast<float>(r0[0] * x + r0[1] * y + r0[2]), static_cast<float>(r1[0] * x + r1[1] * y + r1[2]), 0.0f,
                                     static_cast<float>(r2[0] * x + r2[1] * y + r2[2]), static_cast<float>(entry.geometry.uvs[i * 2]), static_cast<float>(entry.geometry.uvs[i * 2 + 1]),
                                     static_cast<float>(entry.geometry.locals[i * 2]), static_cast<float>(entry.geometry.locals[i * 2 + 1])});
  }
  entry.mesh = device_.createMesh(vertices, entry.geometry.indices);
  return entry;
}

// Slice input masks are rasterised in slice-local space (they follow rotation and flips).
const gpu::Texture* OutputMapper::sliceMask(Entry& entry, const Value& slice) {
  const Value* mask = member(slice, "mask");
  if (!mask || !isTrue(member(*mask, "enabled"))) return nullptr;
  const std::string key = json::serialize(json::Array{*mask}) + entry.signature;
  if (entry.maskKey == key && entry.mask) return entry.mask.get();
  const Value* input = member(slice, "input");
  const SliceInput local = input ? fromjson::sliceInput(*input) : SliceInput{};
  std::function<Point(Point)> toLocal;
  double w, h;
  if (text(member(slice, "type")) == "polygon") {
    const Rect b = polygonBounds(local.points);
    w = b.width ? b.width : 1;
    h = b.height ? b.height : 1;
    toLocal = [=](Point p) { const double u = (p.x - b.x) / w, v = (p.y - b.y) / h; return Point{local.flipH ? 1 - u : u, local.flipV ? 1 - v : v}; };
  } else {
    const Rect r = local.rect;
    const double rad = -local.rotation * 3.14159265358979323846 / 180, c = std::cos(rad), s = std::sin(rad);
    const double cx = r.x + r.width / 2, cy = r.y + r.height / 2;
    w = r.width;
    h = r.height;
    toLocal = [=](Point p) {
      const double dx = p.x - cx, dy = p.y - cy;
      const double u = (dx * c - dy * s) / r.width + 0.5, v = (dx * s + dy * c) / r.height + 0.5;
      return Point{local.flipH ? 1 - u : u, local.flipV ? 1 - v : v};
    };
  }
  const double scale = 512 / std::max(w, h);
  const int mw = std::max(8, static_cast<int>(std::lround(w * scale))), mh = std::max(8, static_cast<int>(std::lround(h * scale)));
  const Value* points = member(*mask, "points");
  std::vector<Point> path;
  for (const Point& p : flattenPath(points ? fromjson::pathPoints(*points) : std::vector<PathPoint>{}, text(member(*mask, "mode")), 24)) {
    const Point l = toLocal(p);
    path.push_back({l.x * mw, l.y * mh});
  }
  std::vector<float> alpha = coverage(path, mw, mh);
  if (isTrue(member(*mask, "invert"))) for (float& a : alpha) a = 1 - a;
  // Uploaded without a flip: row 0 is local v == 0.
  entry.mask = alphaTexture(device_, alpha, mw, mh, false);
  entry.maskKey = key;
  return entry.mask.get();
}

const gpu::Texture* OutputMapper::screenMask(const Value& screen, std::uint32_t width, std::uint32_t height) {
  const Value* masks = member(screen, "masks");
  json::Array enabled;
  if (masks && masks->isArray()) for (const Value& mask : masks->asArray()) if (isTrue(member(mask, "enabled"))) enabled.push_back(mask);
  if (enabled.empty()) return nullptr;
  const std::string key = json::serialize(json::Array{static_cast<double>(width), static_cast<double>(height), enabled});
  if (key == screenMaskKey_ && screenMask_) return screenMask_.get();
  const double scale = std::min(1.0, 2048.0 / std::max(width, height));
  const int mw = std::max(1, static_cast<int>(std::lround(width * scale))), mh = std::max(1, static_cast<int>(std::lround(height * scale)));
  std::vector<float> alpha(static_cast<std::size_t>(mw) * mh, 1);
  for (const Value& mask : enabled) {
    // Non-inverted masks keep their inside (crop); inverted masks cut a hole.
    std::vector<Point> path;
    const Value* points = member(mask, "points");
    for (const Point& p : flattenPath(points ? fromjson::pathPoints(*points) : std::vector<PathPoint>{}, text(member(mask, "mode")), 24)) path.push_back({p.x * scale, p.y * scale});
    const std::vector<float> inside = coverage(path, mw, mh);
    const bool invert = isTrue(member(mask, "invert"));
    for (std::size_t i = 0; i < alpha.size(); ++i) alpha[i] *= invert ? 1 - inside[i] : inside[i];
  }
  // Uploaded flipped (UNPACK_FLIP_Y): row 0 is the bottom, sampled with screen uv.
  screenMask_ = alphaTexture(device_, alpha, mw, mh, true);
  screenMaskKey_ = key;
  return screenMask_.get();
}

// drawTestCard(): grid, diagonals, circle, colour bars, grey ramp, the screen
// name and size, a border and every enabled slice's outline and name.
const gpu::Texture* OutputMapper::testCard(const Value& screen, std::uint32_t width, std::uint32_t height) {
  const Value* slices = member(screen, "slices");
  json::Array outline;
  if (slices && slices->isArray())
    for (const Value& slice : slices->asArray()) outline.push_back(json::Array{text(member(slice, "name")), !isFalse(member(slice, "enabled")), fromjson::signature(slice)});
  const std::string key = json::serialize(json::Array{static_cast<double>(width), static_cast<double>(height), text(member(screen, "name")), outline});
  if (key == cardKey_ && card_) return card_.get();
  media::Canvas2D ctx(width, height);
  const double w = width, h = height;
  ctx.fillRect(0, 0, w, h, media::parseColor("#202020"));
  const double cell = std::max(16.0, std::round(std::min(w, h) / 12));
  std::vector<std::array<double, 4>> grid;
  for (double x = std::fmod(w / 2, cell); x <= w; x += cell) grid.push_back({std::round(x) + 0.5, 0, std::round(x) + 0.5, h});
  for (double y = std::fmod(h / 2, cell); y <= h; y += cell) grid.push_back({0, std::round(y) + 0.5, w, std::round(y) + 0.5});
  ctx.strokeSegments(grid, media::parseColor("#5a5a5a"), 1);
  const double thick = std::max(2.0, cell / 16);
  ctx.strokeSegments({{0, 0, w, h}, {w, 0, 0, h}}, media::parseColor("#d8d8d8"), thick);
  ctx.strokeCircle(w / 2, h / 2, std::min(w, h) * 0.42, media::parseColor("#d8d8d8"), thick);
  const char* bars[] = {"#c0c0c0", "#c0c000", "#00c0c0", "#00c000", "#c000c0", "#c00000", "#0000c0"};
  const double bw = w * 0.6 / 7, by = h / 2 - cell, bx = w * 0.2;
  for (int i = 0; i < 7; ++i) ctx.fillRect(bx + i * bw, by, std::ceil(bw), cell * 1.2, media::parseColor(bars[i]));
  for (int i = 0; i < 8; ++i) {
    const double v = std::round(i * 255.0 / 7) / 255;
    ctx.fillRect(bx + i * w * 0.6 / 8, by + cell * 1.2, std::ceil(w * 0.6 / 8), cell * 0.5, {v, v, v, 1});
  }
  ctx.fillText(text(member(screen, "name")) + "  " + std::to_string(width) + " \u00d7 " + std::to_string(height), w / 2, by - cell * 0.8, std::max(10.0, std::round(cell * 0.7)), 600,
               media::Canvas2D::Align::Center, media::Canvas2D::Baseline::Middle, {1, 1, 1, 1});
  const double border = std::max(2.0, cell / 10);
  ctx.strokeRect(border / 2, border / 2, w - border, h - border, {1, 1, 1, 1}, border);
  if (slices && slices->isArray()) {
    std::size_t index = 0;
    for (const Value& slice : slices->asArray()) {
      const std::size_t at = index++;
      if (isFalse(member(slice, "enabled"))) continue;
      const std::vector<Point> points = sliceOutputOutline(fromjson::slice(slice));
      std::vector<std::array<double, 2>> path;
      Point c{};
      for (const Point& p : points) { path.push_back({p.x, p.y}); c.x += p.x / points.size(); c.y += p.y / points.size(); }
      const media::Rgba color = media::parseColor(kIdentifyColors[at % 8]);
      ctx.strokePath(path, true, color, std::max(2.0, cell / 12));
      ctx.fillText(text(member(slice, "name")), c.x, c.y + cell * 1.8, std::max(10.0, std::round(cell * 0.45)), 400, media::Canvas2D::Align::Center, media::Canvas2D::Baseline::Middle, color);
    }
  }
  card_ = flippedTexture(device_, ctx);
  cardKey_ = key;
  return card_.get();
}

// drawOverlay(): the identify tint and label, and the FPS/time/info box.
const gpu::Texture* OutputMapper::overlay(const Value& screen, const Options& options, std::uint32_t deviceWidth, std::uint32_t deviceHeight) {
  if (!options.identify && !options.showFPS && !options.showInfo && !options.testCard) return nullptr;
  const Value* device = member(screen, "device");
  const std::string key = json::serialize(json::Array{options.identify, options.showFPS, options.showInfo, options.testCard, options.label, options.identifyColor,
                                                      text(member(screen, "name")), device ? *device : Value(), static_cast<double>(deviceWidth), static_cast<double>(deviceHeight)});
  const double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const bool live = options.showFPS || options.showInfo || options.testCard;
  if (key == overlayKey_ && overlay_ && !(live && now - overlayTime_ >= 250)) return overlay_.get();
  const double scale = std::min(1.0, 2048.0 / std::max(deviceWidth, deviceHeight));
  const auto width = static_cast<std::uint32_t>(std::max(1.0, std::round(deviceWidth * scale))), height = static_cast<std::uint32_t>(std::max(1.0, std::round(deviceHeight * scale)));
  media::Canvas2D ctx(width, height);
  const double w = width, h = height, unit = std::max(10.0, std::round(std::min(w, h) / 30));
  const std::string name = text(member(screen, "name"));
  if (options.identify) {
    std::string color = options.identifyColor;
    if (color.empty()) {
      std::int32_t hash = 7;
      for (unsigned char c : text(member(screen, "id"))) hash = static_cast<std::int32_t>(static_cast<std::int64_t>(hash) * 31 + c);
      color = kIdentifyColors[std::abs(static_cast<long long>(hash)) % 8];
    }
    ctx.fillRect(0, 0, w, h, media::parseColor(color), 0.55);
    std::string label = options.label.empty() ? name : options.label;
    if (label.size() > 8) label = label.substr(0, 8);
    ctx.fillText(label, w / 2, h * 0.45, std::round(std::min(w, h) * 0.45), 700, media::Canvas2D::Align::Center, media::Canvas2D::Baseline::Middle, {1, 1, 1, 1});
    ctx.fillText(name, w / 2, h * 0.8, unit * 1.4, 600, media::Canvas2D::Align::Center, media::Canvas2D::Baseline::Middle, {1, 1, 1, 1});
  }
  std::vector<std::string> lines;
  if (options.showFPS) lines.push_back(std::to_string(static_cast<long long>(std::round(options.fps))) + " fps");
  if (options.testCard) lines.push_back(localTime());
  if (options.showInfo) {
    const std::string type = device ? text(member(*device, "type")) : "";
    lines.push_back(name);
    lines.push_back(type == "display" ? "Display " + text(member(*device, "displayId")) : type == "spout" ? "Spout: " + text(member(*device, "name"))
                    : type == "ndi" ? "NDI\u00ae: " + text(member(*device, "name")) : "Virtual output");
    lines.push_back("Output " + std::to_string(deviceWidth) + " \u00d7 " + std::to_string(deviceHeight));
    lines.push_back("Window " + std::to_string(deviceWidth) + " \u00d7 " + std::to_string(deviceHeight));
    lines.push_back("Renderer " + options.renderer);
  }
  if (!lines.empty()) {
    double widest = 0;
    for (const auto& line : lines) widest = std::max(widest, ctx.measureText(line, unit, 400));
    ctx.fillRect(unit / 2, unit / 2, widest + unit, lines.size() * unit * 1.3 + unit * 0.6, {0, 0, 0, 0.7});
    for (std::size_t i = 0; i < lines.size(); ++i)
      ctx.fillText(lines[i], unit, unit * 0.8 + i * unit * 1.3, unit, 400, media::Canvas2D::Align::Left, media::Canvas2D::Baseline::Top, media::parseColor("#84ffd4"));
  }
  overlay_ = flippedTexture(device_, ctx);
  overlayKey_ = key;
  overlayTime_ = now;
  return overlay_.get();
}

int OutputMapper::render(const Value& screen, const Options& options) {
  frame_++;
  const double time = options.time;
  if (hasLastTime_) { const double dt = time - lastTime_; if (dt > 0 && dt < 1) frameTime_ = frameTime_ * 0.8 + dt * 0.2; }
  lastTime_ = time;
  hasLastTime_ = true;
  const Value* device = member(screen, "device");
  const auto width = static_cast<std::uint32_t>(std::clamp(number(device ? member(*device, "width") : nullptr, 1920), 1.0, 16384.0));
  const auto height = static_cast<std::uint32_t>(std::clamp(number(device ? member(*device, "height") : nullptr, 1080), 1.0, 16384.0));
  const bool on = !isFalse(member(screen, "enabled"));
  const double delay = on ? std::clamp(number(member(screen, "delay"), 0), 0.0, 100.0) : 0;
  if (!delay) for (auto& [id, source] : sources_) { (void)id; source.ring.reset(); }
  if (!scene_ || scene_->width() != width || scene_->height() != height) {
    scene_ = device_.createTexture(width, height);
    output_ = device_.createTexture(width, height);
  }
  device_.clear(*scene_);
  int drawn = 0;
  const Value* slices = member(screen, "slices");
  std::vector<const Value*> active;
  if (on && !options.testCard && slices && slices->isArray()) for (const Value& slice : slices->asArray()) active.push_back(&slice);
  auto visible = [](const Value& slice) { return !isFalse(member(slice, "enabled")) && !isTrue(member(slice, "bypass")); };
  bool solo = false;
  for (const Value* slice : active) if (isTrue(member(*slice, "solo")) && visible(*slice)) { solo = true; break; }
  // Resolve (delay) every visible source before drawing.
  for (const Value* slice : active)
    if (visible(*slice) && (!solo || isTrue(member(*slice, "solo")))) {
      const Value* input = member(*slice, "input");
      source(input ? text(member(*input, "source")) : "", delay, time);
    }
  // The first slice in the list is the front-most one.
  for (auto it = active.rbegin(); it != active.rend(); ++it) {
    const Value& slice = **it;
    if (!visible(slice) || (solo && !isTrue(member(slice, "solo")))) continue;
    const Value* input = member(slice, "input");
    Source* src = source(input ? text(member(*input, "source")) : "", delay, time);
    if (!src || !src->view) continue;
    Entry& e = entry(slice, width, height);
    if (!e.valid || !e.mesh) continue;
    const gpu::Texture* mask = sliceMask(e, slice);
    const Value* edgeValue = member(slice, "softEdge");
    const Value& edge = edgeValue ? *edgeValue : Value();
    auto edgeNumber = [&](const char* key, double fallback) { const Value* v = edge.isObject() ? edge.find(key) : nullptr; return v && v->isNumber() ? v->asNumber() : fallback; };
    // Input rectangles are in composition pixels, also over another screen of
    // any size: it is stretched over the composition.
    const gpu::Texture* measure = src->view;
    if (const std::string id = input ? text(member(*input, "source")) : ""; id.rfind("screen:", 0) == 0)
      if (const auto composition = sources_.find("composition"); composition != sources_.end() && composition->second.texture) measure = composition->second.texture;
    const gpu::UniformValues uniforms{
        {"uSourceSize", {static_cast<double>(measure->width()), static_cast<double>(measure->height())}},
        {"uSourceFlags", {static_cast<double>(src->flags)}},
        {"uUseMask", {mask ? 1.0 : 0.0}},
        {"uEdge", {edgeNumber("left", 0), edgeNumber("right", 0), edgeNumber("top", 0), edgeNumber("bottom", 0)}},
        {"uCurve", {edgeNumber("gamma", 1) ? edgeNumber("gamma", 1) : 1, edgeNumber("power", 2) ? edgeNumber("power", 2) : 2, edgeNumber("luminance", 0.5)}},
        {"uColor", {number(member(slice, "brightness"), 0), number(member(slice, "contrast"), 0), number(member(slice, "opacity"), 1)}},
        {"uGain", {number(member(slice, "red"), 0), number(member(slice, "green"), 0), number(member(slice, "blue"), 0)}},
        {"uFlags", {static_cast<double>((isTrue(member(slice, "isKey")) ? 1 : 0) | (isTrue(member(slice, "blackBg")) ? 2 : 0))}},
    };
    const gpu::Program& program = text(member(slice, "blendMode")) == "add" ? *additive_ : *over_;
    device_.drawMesh(program, *scene_, *e.mesh, uniforms, {{"uSource", src->view}, {"uMask", mask ? mask : white_.get()}});
    drawn++;
  }
  const gpu::Texture* card = options.testCard ? testCard(screen, width, height) : nullptr;
  const gpu::Texture* mask = on ? screenMask(screen, width, height) : nullptr;
  const gpu::Texture* over = overlay(screen, options, width, height);
  device_.draw(*screen_, *output_,
               {{"uUseMask", {mask ? 1.0 : 0.0}}, {"uUseOverlay", {over ? 1.0 : 0.0}}, {"uLine", {card ? 1.0 : 0.0}},
                {"uSize", {static_cast<double>(width), static_cast<double>(height)}}, {"uTime", {time}},
                {"uColor", {on ? number(member(screen, "brightness"), 0) : 0, on ? number(member(screen, "contrast"), 0) : 0, on ? number(member(screen, "opacity"), 1) : 0,
                            on ? number(member(screen, "blackLevel"), 0) : 0}},
                {"uGain", {on ? number(member(screen, "red"), 0) : 0, on ? number(member(screen, "green"), 0) : 0, on ? number(member(screen, "blue"), 0) : 0}}},
               {{"uScene", card ? card : scene_.get()}, {"uMask", mask ? mask : white_.get()}, {"uOverlay", over ? over : white_.get()}});
  // _evict(): drop meshes of slices unused for 120 frames.
  if (frame_ % 60 == 0)
    for (auto it = entries_.begin(); it != entries_.end();) it = frame_ - it->second.used > 120 ? entries_.erase(it) : std::next(it);
  stats_.slices = static_cast<std::uint64_t>(drawn);
  return drawn;
}

}  // namespace prism::output
