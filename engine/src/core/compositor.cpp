#include "core/compositor.h"

#ifdef PRISM_HAS_FFMPEG
#include "media/ffmpeg_video.h"
#endif
#include "audio/audio_track.h"
#include "audio/mixer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <thread>
#include <chrono>
#include <cmath>
#include <iterator>
#include <stdexcept>

#include "media/dxv.h"
#include "media/image_decoder.h"

namespace prism::core {

namespace {
// number() and clamp() from reference/engine.js.
double number(const json::Value* value, double fallback = 0) {
  if (value && value->isNumber() && std::isfinite(value->asNumber())) return value->asNumber();
  if (value && value->isBool()) return value->asBool() ? 1 : 0;  // Number(true) === 1
  return fallback;
}
double clamp01(const json::Value* value, double fallback) {
  // clamp(v ?? fallback): a missing value takes the fallback, a non-number 0.
  const double v = !value || value->isNull() ? fallback : number(value, 0);
  return std::min(1.0, std::max(0.0, v));
}
const json::Value* get(const json::Value& object, const char* key) { return object.isObject() ? object.find(key) : nullptr; }
std::string string(const json::Value& object, const char* key, const std::string& fallback = "") {
  const json::Value* value = get(object, key);
  return value && value->isString() ? value->asString() : fallback;
}
bool truthy(const json::Value* value) {
  if (!value || value->isNull()) return false;
  if (value->isBool()) return value->asBool();
  if (value->isNumber()) return value->asNumber() != 0;
  if (value->isString()) return !value->asString().empty();
  return true;
}
bool isFalse(const json::Value* value) { return value && value->isBool() && !value->asBool(); }
char busOf(const json::Value* value) {
  if (!value || !value->isString()) return 0;
  const std::string& text = value->asString();
  if (text == "A" || text == "a") return 'A';
  if (text == "B" || text == "b") return 'B';
  return 0;
}
// crossfadeGain() from reference/model.js.
double crossfadeGain(char bus, double value, const std::string& curve) {
  const double position = std::min(1.0, std::max(0.0, value));
  if (bus != 'A' && bus != 'B') return 1;
  const double toward = bus == 'A' ? 1 - position : position;
  if (curve == "linear") return toward;
  if (curve == "smooth") return std::sin(toward * 3.14159265358979323846 / 2);
  if (curve == "cut") return toward >= 0.5 ? 1 : 0;
  return std::min(1.0, 2 * toward);
}
}  // namespace

struct Compositor::CompileJob {
  std::string key, vertex, fragment;
  std::unique_ptr<gpu::Program> program;
  std::string error;
  bool done = false;
};

Compositor::Compositor(gpu::Device& device, const Catalog& catalog, bool asyncCompile) : device_(device), catalog_(catalog), asyncCompile_(asyncCompile) {
  isf_ = std::make_unique<IsfRuntime>(
      device_, [this](const std::string& key) { report(key); },
      [this](const std::string& key, const std::string& vertex, const std::string& fragment, std::string& error) { return pooledProgram(key, vertex, fragment, error); },
      [this](const std::string& url, std::string& error) -> std::shared_ptr<const media::Image> {
        struct Decoded { media::Image image; std::string error; };
        const std::shared_ptr<Decoded> decoded = opened<Decoded>("a" + url, [url] {
          Decoded out;
          try {
            out.image = media::decodeDataUrl(url);
            // Textures have their bottom row first.
            const std::size_t row = static_cast<std::size_t>(out.image.width) * 4;
            for (std::uint32_t y = 0; y < out.image.height / 2; ++y)
              std::swap_ranges(out.image.rgba.begin() + static_cast<std::ptrdiff_t>(row * y), out.image.rgba.begin() + static_cast<std::ptrdiff_t>(row * (y + 1)), out.image.rgba.begin() + static_cast<std::ptrdiff_t>(row * (out.image.height - 1 - y)));
          } catch (const std::exception& problem) {
            out.error = problem.what();
            if (out.error.empty()) out.error = "cannot be read";
          }
          return out;
        });
        if (!decoded) return nullptr;
        error = decoded->error;
        return error.empty() ? std::shared_ptr<const media::Image>(decoded, &decoded->image) : nullptr;
      });
  if (asyncCompile_) {
    const unsigned threads = std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u);
    for (unsigned i = 0; i < threads; ++i) workers_.emplace_back([this] { compileLoop(); });
  }
}

Compositor::~Compositor() {
  {
    std::lock_guard lock(poolMutex_);
    stopping_ = true;
  }
  poolWake_.notify_all();
  for (auto& worker : workers_) worker.join();
}

void Compositor::compileLoop() {
  for (;;) {
    std::shared_ptr<CompileJob> job;
    {
      std::unique_lock lock(poolMutex_);
      poolWake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
      if (stopping_) return;
      job = queue_.front();
      queue_.pop_front();
    }
    std::unique_ptr<gpu::Program> program;
    std::string error;
    try {
      program = device_.createProgram(job->vertex, job->fragment, gpu::Filter::Linear, gpu::Blend::None);
    } catch (const std::exception& problem) {
      error = problem.what();
    }
    {
      std::lock_guard lock(poolMutex_);
      job->program = std::move(program);
      job->error = std::move(error);
      job->done = true;
    }
    poolDone_.notify_all();
  }
}

gpu::Program* Compositor::catalogProgram(const std::string& key, const std::string& fragment) {
  if (const auto found = programs_.find(key); found != programs_.end()) return found->second.get();
  if (failedPrograms_.count(key)) return nullptr;
  if (!asyncCompile_) {
    try {
      return &program(key, fragment);
    } catch (const std::exception&) {
      failedPrograms_.insert(key);
      programs_.erase(key);
      throw;
    }
  }
  std::string error;
  gpu::Program* ready = pooledProgram(key, catalog_.vertexShader(), fragment, error);
  if (!ready && !error.empty()) {
    failedPrograms_.insert(key);
    report("compile:" + key + ": " + error.substr(0, 300));
  }
  return ready;
}

gpu::Program* Compositor::pooledProgram(const std::string& key, const std::string& vertex, const std::string& fragment, std::string& error) {
  if (const auto found = programs_.find(key); found != programs_.end()) return found->second.get();
  if (!asyncCompile_) {
    try {
      return (programs_[key] = device_.createProgram(vertex, fragment, gpu::Filter::Linear, gpu::Blend::None)).get();
    } catch (const std::exception& problem) {
      programs_.erase(key);
      error = problem.what();
      if (error.empty()) error = "does not compile";
      return nullptr;
    }
  }
  std::lock_guard lock(poolMutex_);
  auto& job = jobs_[key];
  if (!job) {
    job = std::make_shared<CompileJob>();
    job->key = key;
    job->vertex = vertex;
    job->fragment = fragment;
    queue_.push_back(job);
    poolWake_.notify_one();
    return nullptr;
  }
  if (!job->done) return nullptr;
  const std::shared_ptr<CompileJob> done = std::move(job);
  jobs_.erase(key);
  if (!done->program) {
    error = done->error.empty() ? "does not compile" : done->error;
    return nullptr;
  }
  return (programs_[key] = std::move(done->program)).get();
}

bool Compositor::hasPendingPrograms() {
  std::lock_guard lock(poolMutex_);
  return std::any_of(jobs_.begin(), jobs_.end(), [](const auto& item) { return !item.second->done; });
}

bool Compositor::flushPrograms() {
  std::unique_lock lock(poolMutex_);
  const bool pending = !jobs_.empty();
  poolDone_.wait(lock, [this] { return std::all_of(jobs_.begin(), jobs_.end(), [](const auto& item) { return item.second->done; }); });
  return pending;
}

void Compositor::report(const std::string& key) {
  if (reported_.insert(key).second) errors_.push_back(key);
}

std::vector<std::string> Compositor::takeErrors() {
  std::vector<std::string> out;
  out.swap(errors_);
  return out;
}

void Compositor::load(json::Value project) {
  if (!project.isObject()) throw std::runtime_error("The project must be an object.");
  const json::Value* layers = project.find("layers");
  if (!layers || !layers->isArray()) throw std::runtime_error("The project has no layers array.");
  loaded_ = std::move(project);
  project_ = loaded_;
  index();
  collectMasks();
}

void Compositor::index() {
  clips_.clear();
  for (const auto& layer : project_.find("layers")->asArray()) {
    const json::Value* decks = get(layer, "clips");
    if (!decks || !decks->isObject()) continue;
    for (const auto& [deck, slots] : decks->asObject()) {
      (void)deck;
      if (!slots.isArray()) continue;
      for (const auto& clip : slots.asArray()) {
        if (const json::Value* id = get(clip, "id"); id && id->isString()) clips_[id->asString()] = &clip;
      }
    }
  }
}

void Compositor::ensureTargets(std::uint32_t width, std::uint32_t height) {
  if (width == width_ && height == height_ && !targets_.empty()) return;
  width_ = width;
  height_ = height;
  targets_.clear();
  bus_.clear();
  for (int i = 0; i < 8; ++i) targets_.push_back(device_.createTexture(width, height));
  for (int i = 0; i < 4; ++i) bus_.push_back(device_.createTexture(width, height));
  output_ = device_.createTexture(width, height);
  sizes_.clear();
}

void Compositor::fullFrame(gpu::Texture* target) {
  sizes_[target] = {static_cast<double>(width_), static_cast<double>(height_), static_cast<double>(width_), static_cast<double>(height_)};
}

Compositor::Size Compositor::sizeOf(const gpu::Texture* texture) const {
  const auto found = sizes_.find(texture);
  return found != sizes_.end() ? found->second : Size{};
}

namespace {
// A "yuv" frame (media::VideoFrame) to RGB. The planes have their top row
// first, the target its bottom row.
constexpr const char* kYuvFragment = R"(#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uLuma;
uniform sampler2D uChroma;
uniform sampler2D uChromaR;
uniform bool uPairs;
uniform vec2 uShift;
uniform vec4 uRed;
uniform vec4 uGreen;
uniform vec4 uBlue;
void main() {
  vec2 at = vec2(uv.x, 1.0-uv.y);
  vec2 chroma = texture(uChroma,at+uShift).rg;
  if (!uPairs) chroma.g = texture(uChromaR,at+uShift).r;
  vec4 code = vec4(texture(uLuma,at).r, chroma, 1.0);
  frag = vec4(clamp(vec3(dot(code,uRed),dot(code,uGreen),dot(code,uBlue)),0.0,1.0),1.0);
}
)";
}  // namespace

gpu::Program& Compositor::program(const std::string& key, const std::string& fragment, gpu::Blend blend) {
  auto& slot = programs_[key];
  if (!slot) slot = device_.createProgram(catalog_.vertexShader(), fragment, gpu::Filter::Linear, blend);
  return *slot;
}

void Compositor::copy(const gpu::Texture& input, gpu::Texture& target, double opacity, bool opaque, bool additive) {
  auto& copyProgram = additive ? program("copy+add", catalog_.pass("copy"), gpu::Blend::Additive) : program("copy", catalog_.pass("copy"));
  device_.draw(copyProgram, target, {{"uOpacity", {opacity}}, {"uOpaque", {opaque ? 1.0 : 0.0}}}, {{"uImage", &input}});
  sizes_[&target] = sizeOf(&input);
}

void Compositor::composite(const gpu::Texture& base, const gpu::Texture& top, gpu::Texture& target, const std::string& mode, double opacity, double now, bool transition) {
  std::string name = mode;
  if (name.rfind("isf:", 0) == 0) {
    // An ISF transition mixes from below to above, its progress the opacity.
    if (const json::Value* entry = catalog_.transition(name))
      if (const gpu::Texture* output = isf_->run("mix:" + name, *entry, {nullptr, &base, &top, nullptr}, nullptr, opacity, now, width_, height_)) {
        copy(*output, target, 1);
        sizes_[&target] = sizeOf(&top);
        return;
      }
    // Crossfades until its shader is there (or when it does not compile).
    name = "normal";
    transition = true;
  }
  device_.draw(program("composite", catalog_.blendFragment()), target,
               {{"uBlend", {static_cast<double>(catalog_.blendIndex(name))}}, {"uOpacity", {opacity}}, {"uTime", {now}},
                {"uResolution", {static_cast<double>(width_), static_cast<double>(height_)}}, {"uTransition", {transition ? 1.0 : 0.0}}},
               {{"uBase", &base}, {"uTop", &top}});
  sizes_[&target] = sizeOf(&top);
}

gpu::Texture* Compositor::channels(const json::Value& clip, gpu::Texture* input) {
  const bool red = !isFalse(get(clip, "red")), green = !isFalse(get(clip, "green")), blue = !isFalse(get(clip, "blue"));
  if (red && green && blue) return input;
  gpu::Texture* target = input == targets_[1].get() ? targets_[0].get() : targets_[1].get();
  device_.draw(program("channels", catalog_.pass("channels")), *target, {{"uChannels", {red ? 1.0 : 0.0, green ? 1.0 : 0.0, blue ? 1.0 : 0.0}}}, {{"uImage", input}});
  sizes_[target] = sizeOf(input);
  return target;
}

gpu::Texture* Compositor::source(const json::Value& clip, double time) {
  const std::string kind = string(clip, "kind");
  if (kind == "effect") {
    // Effect clips process everything beneath them (an adjustment layer).
    if (!routerBase_) return nullptr;
    copy(*routerBase_, *targets_[0], 1);
    fullFrame(targets_[0].get());
    return targets_[0].get();
  }
  if (kind == "image") return imageSource(clip, time);
  if (kind == "video") return videoSource(clip, time, currentPosition_);
  if (kind != "source") {
    report("unimplemented:media");  // audio: 1E
    return nullptr;
  }
  const SourceDefinition* definition = catalog_.source(string(clip, "source"));
  if (!definition) {
    // The WebGL engine draws the legacy plasma for unknown ids; not ported.
    report("unimplemented:unknown-source");
    return nullptr;
  }
  if (definition->kind == "router") return routerSource(clip);
  if (definition->kind == "canvas" && definition->id == "text-animator") return canvasSource(clip, *definition, time);
  if (definition->kind == "isf") {
    // _isfSource(): the clip colour is the source's colour parameter here too.
    json::Object merged;
    if (const json::Value* params = get(clip, "params"); params && params->isObject()) merged = params->asObject();
    const std::string color = string(clip, "color");
    const bool hasColorParam = std::any_of(definition->params.begin(), definition->params.end(), [](const Param& p) { return p.key == "color" && p.type == "color"; });
    if (hasColorParam && color.size() == 7 && color[0] == '#') merged["color"] = color;
    const json::Value params(merged);
    gpu::Texture* target = runIsf("src:" + string(clip, "id"), definition->entry, {nullptr, nullptr, nullptr, routerBase_}, &params, time, nullptr);
    return target ? channels(clip, target) : nullptr;
  }
  if (definition->kind == "capture" || definition->kind == "screen" || definition->kind == "spout" || definition->kind == "ndi") return liveSource(clip, *definition);
  if (definition->kind != "shader") {
    report("unimplemented:source:" + definition->kind);  // ISF, canvas, router, capture: 1C and later
    return nullptr;
  }
  gpu::UniformValues uniforms{{"uResolution", {static_cast<double>(width_), static_cast<double>(height_)}},
                              {"uAspect", {static_cast<double>(width_) / height_}}, {"uTime", {time}}, {"uBeat", {beat_}}, {"uAudio", {audioLevels_.begin(), audioLevels_.end()}}};
  // The clip colour is the source's colour parameter (_sourceParams).
  const json::Value* params = get(clip, "params");
  const std::string color = string(clip, "color");
  const bool colorValid = color.size() == 7 && color[0] == '#' && std::all_of(color.begin() + 1, color.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
  for (const Param& param : definition->params) {
    if (param.type == "text" || param.uniform.empty()) continue;
    json::Value colorValue;
    const json::Value* value = params ? params->find(param.key) : nullptr;
    if (param.key == "color" && param.type == "color" && colorValid) { colorValue = color; value = &colorValue; }
    uniforms[param.uniform] = paramUniform(param, value);
  }
  gpu::Program* compiled = nullptr;
  try {
    compiled = catalogProgram("src:" + definition->id, definition->fragment);
  } catch (const std::exception&) {
    report("compile:src:" + definition->id);
    return nullptr;
  }
  if (!compiled) return nullptr;  // still compiling (or failed): nothing to draw yet
  device_.draw(*compiled, *targets_[0], uniforms, {});
  fullFrame(targets_[0].get());
  return channels(clip, targets_[0].get());
}

gpu::Texture* Compositor::liveSource(const json::Value& clip, const SourceDefinition& definition) {
  const json::Value* params = get(clip, "params");
  const json::Value none;
  const json::Value& values = params && params->isObject() ? *params : none;
  media::LiveRequest request;
  request.kind = definition.kind;
  request.device = string(values, request.kind == "spout" ? "sender" : request.kind == "ndi" ? "source" : "device");
  request.width = static_cast<int>(std::clamp(number(get(values, "width"), 1280), 16.0, 7680.0));
  request.height = static_cast<int>(std::clamp(number(get(values, "height"), 720), 16.0, 4320.0));
  request.mirror = truthy(get(values, "mirror"));
  request.cursor = !isFalse(get(values, "cursor"));
  Live& live = lives_[request.key()];
  live.used = frameIndex_;
  if (!live.input) live.input = std::make_unique<media::LiveInput>(request, !asyncCompile_);
  bool fresh = live.input->take(live.sequence, live.frame);
  // Test rendering waits for the first picture.
  for (int i = 0; !asyncCompile_ && !fresh && !live.texture && i < 300 && live.input->error().empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    fresh = live.input->take(live.sequence, live.frame);
  }
  if (fresh) {
    device_.fill(live.texture, live.frame.width, live.frame.height, live.frame.pixels.data());
  }
  if (const std::string problem = live.input->error(); !problem.empty()) report("live:" + problem);
  return live.texture ? drawMedia(clip, *live.texture, live.texture->width(), live.texture->height(), live.frame.alpha) : nullptr;
}

Compositor::Transform Compositor::transformOf(const json::Value& owner, bool dimensionsOnly) {
  Transform t;
  if (!dimensionsOnly) {
    t.scale = number(get(owner, "scale"), 1);
    t.x = number(get(owner, "x"));
    t.y = number(get(owner, "y"));
    t.anchorX = number(get(owner, "anchorX"));
    t.anchorY = number(get(owner, "anchorY"));
    t.anchorZ = number(get(owner, "anchorZ"));
    t.rotation = number(get(owner, "rotation"));
    t.rotationX = number(get(owner, "rotationX"));
    t.rotationY = number(get(owner, "rotationY"));
  }
  if (const json::Value* width = get(owner, "width"); width && !width->isNull()) t.width = number(width, width_);
  if (const json::Value* height = get(owner, "height"); height && !height->isNull()) t.height = number(height, height_);
  t.widthEnabled = truthy(get(owner, "widthEnabled"));
  t.heightEnabled = truthy(get(owner, "heightEnabled"));
  return t;
}

// inverseSurface() from reference/engine.js: a camera looking at the composition
// centre with a 60 degree vertical field of view. Returns false when the
// plane is edge-on. `out` is column-major, as uniformMatrix3fv takes it.
bool Compositor::inverseSurface(const Transform& t, double scaleX, double scaleY, std::array<double, 9>& out) const {
  const double pi = 3.14159265358979323846;
  const double rx = t.rotationX * pi / 180, ry = t.rotationY * pi / 180, rz = t.rotation * pi / 180;
  const double cx = std::cos(rx), sx = std::sin(rx), cy = std::cos(ry), sy = std::sin(ry), cz = std::cos(rz), sz = std::sin(rz);
  const double r[9] = {cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx, sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx, -sy, cy * sx, cy * cx};
  const double anchor[3] = {t.anchorX * scaleX, -t.anchorY * scaleY, t.anchorZ * t.scale};
  const double position[3] = {t.x * width_, -t.y * height_, 0};
  double offset[3];
  for (int row = 0; row < 3; ++row) offset[row] = position[row] - r[row * 3] * anchor[0] - r[row * 3 + 1] * anchor[1] - r[row * 3 + 2] * anchor[2];
  const double distance = height_ / (2 * std::tan(pi / 6));
  const double a = distance * r[0] * scaleX, b = distance * r[1] * scaleY, c = distance * offset[0];
  const double d = distance * r[3] * scaleX, e = distance * r[4] * scaleY, f = distance * offset[1];
  const double g = -r[6] * scaleX, h = -r[7] * scaleY, i = distance - offset[2];
  const double determinant = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (!std::isfinite(determinant) || std::abs(determinant) < 1e-8) return false;
  const double m[9] = {e * i - f * h, f * g - d * i, d * h - e * g, c * h - b * i, a * i - c * g, b * g - a * h, b * f - c * e, c * d - a * f, a * e - b * d};
  // The WebGL engine uploads a Float32Array.
  for (int k = 0; k < 9; ++k) out[k] = static_cast<float>(m[k] / determinant);
  return true;
}

// _transform(): position, scale, rotation and anchor; at layer scope also the
// layer's width and height overrides.
gpu::Texture* Compositor::transform(gpu::Texture* input, const Transform& t, const std::string& scope) {
  const double width = width_, height = height_;
  const Size size = sizeOf(input);
  double scaleX = t.scale, scaleY = t.scale;
  if (scope == "clip") {
    scaleX *= (t.width ? *t.width : (size.fitWidth > 0 ? size.fitWidth : width)) / width;
    scaleY *= (t.height ? *t.height : (size.fitHeight > 0 ? size.fitHeight : height)) / height;
  } else if (scope == "layer") {
    if (t.widthEnabled && t.width) scaleX *= *t.width / std::max(0.001, size.contentWidth > 0 ? size.contentWidth : width);
    if (t.heightEnabled && t.height) scaleY *= *t.height / std::max(0.001, size.contentHeight > 0 ? size.contentHeight : height);
  }
  const bool moved = scaleX != 1 || scaleY != 1 || t.x != 0 || t.y != 0 || t.anchorX != 0 || t.anchorY != 0 || t.anchorZ != 0 ||
                     std::fmod(t.rotation, 360.0) != 0 || std::fmod(t.rotationX, 360.0) != 0 || std::fmod(t.rotationY, 360.0) != 0;
  if (!moved) return input;
  gpu::Texture* target = input == targets_[0].get() ? targets_[1].get() : targets_[0].get();
  std::array<double, 9> inverse{};
  const bool valid = inverseSurface(t, scaleX, scaleY, inverse);
  device_.draw(program("transform", catalog_.pass("transform")), *target,
               {{"uValid", {valid ? 1.0 : 0.0}}, {"uInverse", std::vector<double>(inverse.begin(), inverse.end())}, {"uResolution", {width, height}}},
               {{"uImage", input}});
  Size result = size;
  result.contentWidth = (size.contentWidth > 0 ? size.contentWidth : width) * scaleX;
  result.contentHeight = (size.contentHeight > 0 ? size.contentHeight : height) * scaleY;
  sizes_[target] = result;
  return target;
}

// _process(): the effects, mask and transform stages in the owner's render
// order. Effects and masks are not ported yet; they are reported and skipped.
gpu::Texture* Compositor::process(gpu::Texture* input, const json::Value& owner, const char* scope, bool ignoreDimensions) {
  std::vector<std::string> stages;
  if (const json::Value* order = get(owner, "renderOrder"); order && order->isArray()) {
    for (const auto& item : order->asArray()) if (item.isString()) stages.push_back(item.asString());
  }
  for (const char* stage : {"effects", "mask", "transform"}) stages.push_back(stage);
  std::set<std::string> done;
  for (const std::string& stage : stages) {
    if (!done.insert(stage).second) continue;
    if (stage == "effects") {
      if (const json::Value* effects = get(owner, "effects"); effects && effects->isArray()) input = runEffects(input, *effects);
    } else if (stage == "mask") {
      input = mask(input, owner, scope);
    } else if (stage == "transform") {
      Transform t = transformOf(owner);
      if (ignoreDimensions) t.widthEnabled = t.heightEnabled = false;
      input = transform(input, t, scope);
    }
  }
  return input;
}

gpu::Texture* Compositor::scratch(const gpu::Texture* a, const gpu::Texture* b) {
  for (gpu::Texture* target : {targets_[0].get(), targets_[1].get(), targets_[5].get()}) if (target != a && target != b) return target;
  return targets_[5].get();
}

// _effects(): each enabled effect in order, mixed with its input by its own
// opacity and blend (alpha crossfades, so a full-opacity key shows only the key).
gpu::Texture* Compositor::runEffects(gpu::Texture* input, const json::Value& effects) {
  gpu::Texture* current = input;
  for (const auto& effect : effects.asArray()) {
    if (isFalse(get(effect, "enabled"))) continue;
    const double opacity = clamp01(get(effect, "opacity"), 1);
    if (opacity <= 0) continue;
    const std::string type = string(effect, "type");
    gpu::Texture* output = nullptr;
    if (const EffectDefinition* definition = catalog_.effect(type)) output = runEffect(current, effect, *definition);
    else if (catalog_.legacyEffect(type)) output = legacyEffect(current, effect, catalog_.legacyEffect(type));
    if (!output) continue;
    const std::string blend = string(effect, "blend", "normal");
    const bool normal = catalog_.blendIndex(blend) == catalog_.blendIndex("normal") && blend.rfind("isf:", 0) != 0;
    if (opacity >= 1 && normal) { current = output; continue; }
    gpu::Texture* mixed = scratch(current, output);
    const Size size = sizeOf(current);
    composite(*current, *output, *mixed, blend, opacity, now_, normal);
    sizes_[mixed] = size;
    current = mixed;
  }
  return current;
}

// effectParams(): stored params, or an older single `amount`.
const json::Value* Compositor::effectParams(const json::Value& effect, json::Value& holder) {
  if (const json::Value* params = get(effect, "params"); params && !params->isNull()) return params;
  if (const json::Value* amount = get(effect, "amount"); amount && !amount->isNull()) { holder = json::Object{{"amount", *amount}}; return &holder; }
  return nullptr;
}

gpu::Texture* Compositor::runEffect(gpu::Texture* input, const json::Value& effect, const EffectDefinition& definition) {
  json::Value holder;
  const json::Value* params = effectParams(effect, holder);
  if (definition.kind == "isf") return runIsf("fx:" + string(effect, "id"), definition.entry, {input, nullptr, nullptr, routerBase_}, params, now_, input);
  if (definition.kind != "shader" || definition.passes.empty()) {
    report("unimplemented:effect:" + definition.kind + ":" + definition.id);
    return nullptr;
  }
  gpu::Texture* history = nullptr;
  if (definition.feedback) {
    auto& slot = feedback_[string(effect, "id")];
    if (!slot || slot->width() != width_ || slot->height() != height_) slot = device_.createTexture(width_, height_);
    history = slot.get();
    feedbackUsed_[string(effect, "id")] = frameIndex_;
  }
  gpu::Texture* source = input;
  for (std::size_t pass = 0; pass < definition.passes.size(); ++pass) {
    gpu::Program* shader = nullptr;
    try {
      shader = catalogProgram("fx:" + definition.id + ":" + std::to_string(pass), definition.passes[pass]);
    } catch (const std::exception&) {
      report("compile:fx:" + definition.id);
      return nullptr;
    }
    if (!shader) return nullptr;  // still compiling: the effect passes its input through
    gpu::Texture* target = scratch(input, source);
    gpu::UniformValues uniforms{{"uResolution", {static_cast<double>(width_), static_cast<double>(height_)}},
                                {"uAspect", {static_cast<double>(width_) / height_}}, {"uTime", {now_}}, {"uBeat", {beat_}}, {"uAudio", {audioLevels_.begin(), audioLevels_.end()}},
                                {"uPass", {static_cast<double>(pass)}}};
    for (const Param& param : definition.params) {
      if (param.type == "text" || param.uniform.empty()) continue;
      uniforms[param.uniform] = paramUniform(param, params ? params->find(param.key) : nullptr);
    }
    gpu::TextureBindings textures{{"uImage", source}, {"uOriginal", input}};
    if (history) textures["uPrevious"] = history;
    device_.draw(*shader, *target, uniforms, textures);
    sizes_[target] = sizeOf(input);
    source = target;
  }
  if (history) copy(*source, *history, 1);
  return source;
}

// _runIsf(): the ISF output copied into an engine target, sized like
// `sizeFrom` (effects) or full frame (sources).
gpu::Texture* Compositor::runIsf(const std::string& key, const json::Value& entry, const IsfSources& sources, const json::Value* params, double time, gpu::Texture* sizeFrom) {
  const gpu::Texture* output = isf_->run(key, entry, sources, params, 0, time, width_, height_);
  if (!output) return nullptr;
  gpu::Texture* target = sizeFrom ? scratch(sizeFrom) : targets_[0].get();
  copy(*output, *target, 1);
  if (sizeFrom) sizes_[target] = sizeOf(sizeFrom); else fullFrame(target);
  return target;
}

gpu::Texture* Compositor::legacyEffect(gpu::Texture* current, const json::Value& effect, int index) {
  gpu::Texture* target = scratch(current);
  json::Value holder;
  const json::Value* params = effectParams(effect, holder);
  device_.draw(program("legacy-effect", catalog_.pass("effect")), *target,
               {{"uEffect", {static_cast<double>(index)}}, {"uAmount", {number(params ? params->find("amount") : nullptr, 0.5)}}, {"uTime", {now_}},
                {"uResolution", {static_cast<double>(width_), static_cast<double>(height_)}}},
               {{"uImage", current}});
  sizes_[target] = sizeOf(current);
  return target;
}

template <class T, class Load>
std::shared_ptr<T> Compositor::opened(const std::string& name, Load load) {
  if (!asyncCompile_) return std::make_shared<T>(load());
  Opening& item = openings_[name];
  item.asked = frameIndex_;
  if (!item.result.valid()) {
    item.result = std::async(std::launch::async, [load = std::move(load)]() -> std::shared_ptr<void> { return std::make_shared<T>(load()); }).share();
    return nullptr;
  }
  if (item.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
  auto out = std::static_pointer_cast<T>(item.result.get());
  openings_.erase(name);
  return out;
}

void Compositor::forgetOpenings() {
  std::vector<std::shared_future<std::shared_ptr<void>>> movies;
  std::erase_if(openings_, [&](auto& item) {
    auto& [name, entry] = item;
    if (entry.asked + 600 >= frameIndex_ || entry.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    if (name[0] == 'v' || name[0] == 's') movies.push_back(std::move(entry.result));  // they have threads to wait for
    return true;
  });
  if (!movies.empty()) retiring_.push_back(std::async(std::launch::async, [movies = std::move(movies)]() mutable { movies.clear(); }));
}

void Compositor::retire(std::unique_ptr<media::FramePrefetcher> prefetch, std::shared_ptr<media::FfmpegVideo> ffmpeg, std::unique_ptr<media::MediaFile> file) {
  if (!prefetch && !ffmpeg && !file) return;
  struct Old { std::unique_ptr<media::MediaFile> file; std::shared_ptr<media::FfmpegVideo> ffmpeg; std::unique_ptr<media::FramePrefetcher> prefetch; };  // the worker stops first
  auto old = std::make_shared<Old>(Old{std::move(file), std::move(ffmpeg), std::move(prefetch)});
  if (!asyncCompile_) return;
  std::erase_if(retiring_, [](const std::future<void>& done) { return done.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
  retiring_.push_back(std::async(std::launch::async, [old = std::move(old)]() mutable { old.reset(); }));
}

void Compositor::removeVideo(const std::string& id) {
  if (const auto video = videos_.find(id); video != videos_.end()) {
    retire(std::move(video->second.prefetch), std::move(video->second.ffmpeg), std::move(video->second.file));
    videos_.erase(video);
  }
  if (const auto sequence = sequences_.find(id); sequence != sequences_.end()) {
    retire(std::move(sequence->second.prefetch));
    sequences_.erase(sequence);
  }
}

// The images masks use, so a clip does not show uncut the first time it plays.
void Compositor::collectMasks() {
  coming_.clear();
  if (!asyncCompile_) return;
  const auto add = [this](const json::Value& owner) {
    const json::Value* settings = owner.isObject() ? owner.find("mask") : nullptr;
    if (!settings || !settings->isObject() || isFalse(get(*settings, "enabled"))) return;
    const std::string key = "mask:" + string(*settings, "id"), path = string(*settings, "path");
    if (path.empty() || images_.size() + coming_.size() >= maxMedia_) return;
    if (const auto found = images_.find(key); found != images_.end() && found->second.path == path) return;
    coming_.push_back({key, path});
  };
  add(project_);
  if (const json::Value* groups = get(project_, "groups"); groups && groups->isArray()) for (const json::Value& group : groups->asArray()) add(group);
  for (const json::Value& layer : project_.find("layers")->asArray()) {
    add(layer);
    const json::Value* decks = get(layer, "clips");
    if (!decks || !decks->isObject()) continue;
    for (const auto& [deck, slots] : decks->asObject()) if (slots.isArray()) for (const json::Value& clip : slots.asArray()) add(clip);
  }
}

void Compositor::touchMedia(char kind, const std::string& key, const std::string& group) {
  MediaUse& use = mediaUse_[std::string(1, kind) + key];
  use = {kind, key, group, ++mediaClock_, frameIndex_};
}

bool Compositor::hasMedia(char kind, const std::string& key) const {
  switch (kind) {
    case 'i': return images_.count(key) > 0;
    case 'v': return videos_.count(key) > 0;
    case 'g': return gifs_.count(key) > 0;
    case 's': return sequences_.count(key) > 0;
    default: return false;
  }
}

void Compositor::pruneMedia(const std::string& preparingGroup) {
  for (auto use = mediaUse_.begin(); use != mediaUse_.end();) use = hasMedia(use->second.kind, use->second.key) ? std::next(use) : mediaUse_.erase(use);
  if (mediaCount() <= maxMedia_) return;
  std::set<std::string> protectedGroups{preparingGroup};
  for (const auto& [id, use] : mediaUse_) if (frameIndex_ > 0 && use.frame == frameIndex_) protectedGroups.insert(use.group);
  std::vector<MediaUse> idle;
  for (const auto& [id, use] : mediaUse_) if (!protectedGroups.count(use.group)) idle.push_back(use);
  std::sort(idle.begin(), idle.end(), [](const MediaUse& a, const MediaUse& b) { return a.lastUsed < b.lastUsed; });
  for (const MediaUse& entry : idle) {
    if (mediaCount() <= maxMedia_) break;
    for (auto use = mediaUse_.begin(); use != mediaUse_.end();) {
      if (use->second.group != entry.group) { ++use; continue; }
      const MediaUse linked = use->second;
      use = mediaUse_.erase(use);
      if (linked.kind == 'i') images_.erase(linked.key);
      else if (linked.kind == 'v') removeVideo(linked.key);
      else if (linked.kind == 'g') gifs_.erase(linked.key);
      else if (linked.kind == 's') removeVideo(linked.key);
    }
  }
}

const Compositor::MediaImage* Compositor::image(const std::string& key, const std::string& path) {
  touchMedia('i', key, key);
  auto& entry = images_[key];
  if (entry.path == path && (entry.texture || entry.failed)) return entry.failed ? nullptr : &entry;
  const std::shared_ptr<MediaImage> loaded = opened<MediaImage>("i" + key + "\n" + path, [&device = device_, path] {
    MediaImage entry;
    entry.path = path;
    try {
      media::Image decoded = media::decodeImage(path);
      // WebGL uploads with UNPACK_FLIP_Y: row 0 of the texture is the bottom row.
      const std::size_t row = static_cast<std::size_t>(decoded.width) * 4;
      std::vector<std::uint8_t> flipped(decoded.rgba.size());
      for (std::uint32_t y = 0; y < decoded.height; ++y) std::copy_n(decoded.rgba.data() + row * (decoded.height - 1 - y), row, flipped.data() + row * y);
      entry.texture = device.createTexture(decoded.width, decoded.height, flipped.data());
      entry.width = decoded.width;
      entry.height = decoded.height;
      entry.hasAlpha = decoded.hasAlpha;
    } catch (const std::exception& problem) {
      entry.failed = true;
      entry.error = problem.what();
    }
    return entry;
  });
  if (!loaded) return entry.texture ? &entry : nullptr;  // the one before stays until then
  struct Prune { Compositor& self; std::string group; ~Prune() { self.pruneMedia(group); } } prune{*this, key};
  entry = std::move(*loaded);
  if (entry.failed) { report("media:" + path + ": " + entry.error); return nullptr; }
  return &entry;
}

json::Value Compositor::prepareImage(const std::string& key, const std::string& path) {
  const MediaImage* entry = image(key, path);
  if (opening("i" + key + "\n" + path)) return {};
  if (!entry) throw std::runtime_error("Cannot read " + path + ".");
  return json::Object{{"nativeWidth", static_cast<double>(entry->width)}, {"nativeHeight", static_cast<double>(entry->height)}, {"hasAlpha", entry->hasAlpha}};
}

// _source() for an image clip: the SOURCE pass with uSource 0, and the fit
// mode recorded as the target's fit size for the transform stage.
void Compositor::removeImage(const std::string& key) {
  images_.erase(key);
  for (auto gif = gifs_.begin(); gif != gifs_.end();) gif = gif->first == key || gif->second.clipId == key ? gifs_.erase(gif) : std::next(gif);
}

Compositor::Gif* Compositor::openGif(const std::string& key, const std::string& clipId, const std::string& path) {
  touchMedia('g', key, clipId);
  Gif& gif = gifs_[key];
  if (gif.path == path && (gif.animation || gif.failed)) return gif.failed ? nullptr : &gif;
  const std::shared_ptr<Gif> loaded = opened<Gif>("g" + key + "\n" + path, [path, clipId] {
    Gif gif;
    gif.path = path;
    gif.clipId = clipId;
    try {
      gif.animation = media::GifAnimation::open(path);
    } catch (const std::exception& problem) {
      gif.failed = true;
      gif.error = problem.what();
    }
    return gif;
  });
  if (!loaded) return nullptr;
  struct Prune { Compositor& self; std::string group; ~Prune() { self.pruneMedia(group); } } prune{*this, clipId};
  gif = std::move(*loaded);
  if (gif.failed) { report("media:" + path + ": " + gif.error); return nullptr; }
  return &gif;
}

json::Value Compositor::prepareGif(const std::string& key, const std::string& clipId, const std::string& path) {
  Gif* gif = openGif(key, clipId, path);
  if (opening("g" + key + "\n" + path)) return {};
  if (!gif) throw std::runtime_error(gifs_[key].error);
  const media::GifAnimation& animation = *gif->animation;
  json::Object info{{"nativeWidth", static_cast<double>(animation.width())}, {"nativeHeight", static_cast<double>(animation.height())}, {"hasAlpha", animation.hasAlpha()},
                    {"frames", static_cast<double>(animation.frameCount())}};
  // Single-frame GIFs are still images (GifPlayback.open returns null).
  if (animation.frameCount() >= 2) info["duration"] = animation.duration();
  return info;
}

gpu::Texture* Compositor::imageSource(const json::Value& clip, double time) {
  const std::string path = string(clip, "path");
  if (path.empty()) { report("media:no-path"); return nullptr; }  // the engine reads files, not session URLs
  struct Shown { const gpu::Texture* texture; std::uint32_t width, height; bool hasAlpha; } shown{};
  if (media::isGifAsset(path, string(clip, "name"), string(clip, "url"))) {
    Gif* gif = openGif(currentVoiceKey_.empty() ? string(clip, "id") : currentVoiceKey_, string(clip, "id"), path);
    if (!gif) return nullptr;
    media::GifAnimation& animation = *gif->animation;
    // _source(): with a separate audio file the GIF stretches over the clip.
    double imageTime = std::isfinite(time) ? time : currentPosition_ * animation.duration();
    if (const json::Value* audio = get(clip, "audio"); audio && audio->isObject()) imageTime = imageTime * animation.duration() / std::max(0.001, number(get(clip, "duration"), 1));
    const std::size_t index = animation.indexAt(imageTime);
    if (static_cast<std::int64_t>(index) != gif->uploaded || !gif->texture) {
      const std::vector<std::uint8_t>& pixels = animation.frame(index);
      const std::size_t row = static_cast<std::size_t>(animation.width()) * 4;
      std::vector<std::uint8_t> flipped(pixels.size());
      for (std::uint32_t y = 0; y < animation.height(); ++y) std::copy_n(pixels.data() + row * (animation.height() - 1 - y), row, flipped.data() + row * y);
      device_.fill(gif->texture, animation.width(), animation.height(), flipped.data());
      gif->uploaded = static_cast<std::int64_t>(index);
    }
    shown = {gif->texture.get(), animation.width(), animation.height(), animation.hasAlpha()};
  } else {
    const MediaImage* still = image(string(clip, "id"), path);
    if (!still) return nullptr;
    shown = {still->texture.get(), still->width, still->height, still->hasAlpha};
  }
  return drawMedia(clip, *shown.texture, shown.width, shown.height, shown.hasAlpha);
}

gpu::Texture* Compositor::drawMedia(const json::Value& clip, const gpu::Texture& texture, std::uint32_t width, std::uint32_t height, bool hasAlpha) {
  const bool red = !isFalse(get(clip, "red")), green = !isFalse(get(clip, "green")), blue = !isFalse(get(clip, "blue"));
  const double aspect = static_cast<double>(width_) / height_;
  device_.draw(program("source", catalog_.pass("source")), *targets_[0],
               {{"uSource", {0}}, {"uTime", {0}}, {"uColor", {0, 0, 0}}, {"uFit", {1, 1}}, {"uAspect", {aspect}},
                {"uChannels", {red ? 1.0 : 0.0, green ? 1.0 : 0.0, blue ? 1.0 : 0.0}}, {"uIgnoreAlpha", {hasAlpha && isFalse(get(clip, "alpha")) ? 1.0 : 0.0}}},
               {{"uImage", &texture}});
  const double sourceAspect = static_cast<double>(width) / height;
  double fitX = std::min(1.0, sourceAspect / aspect), fitY = std::min(1.0, aspect / sourceAspect);
  const std::string fit = string(clip, "fit");
  if (fit == "cover") { fitX = std::max(1.0, sourceAspect / aspect); fitY = std::max(1.0, aspect / sourceAspect); }
  else if (fit == "width") { fitX = 1; fitY = aspect / sourceAspect; }
  else if (fit == "height") { fitX = sourceAspect / aspect; fitY = 1; }
  else if (fit == "stretch") { fitX = fitY = 1; }
  else if (fit == "original") { fitX = static_cast<double>(width) / width_; fitY = static_cast<double>(height) / height_; }
  sizes_[targets_[0].get()] = {static_cast<double>(width_), static_cast<double>(height_), fitX * width_, fitY * height_};
  return targets_[0].get();
}

Compositor::Video* Compositor::openVideo(const std::string& id, const std::string& path) {
  touchMedia('v', id, id);
  Video& video = videos_[id];
  if (video.path == path && (video.file || video.ffmpeg || video.failed)) return video.failed ? nullptr : &video;
  const std::shared_ptr<Video> loaded = opened<Video>("v" + id + "\n" + path, [path, hardware = hardwareVideo_] { return loadVideo(path, hardware); });
  if (!loaded) return nullptr;
  struct Prune { Compositor& self; std::string group; ~Prune() { self.pruneMedia(group); } } prune{*this, id};
  retire(std::move(video.prefetch), std::move(video.ffmpeg), std::move(video.file));
  video = std::move(*loaded);
  if (video.failed) { report("media:" + path + ": " + video.error); return nullptr; }
  return &video;
}

Compositor::Video Compositor::loadVideo(const std::string& path, bool hardware) {
  (void)hardware;
  Video video;
  video.path = path;
  try {
    // HAP and DXV take the GPU path; everything else (or a file the MOV
    // demuxer cannot read) goes to FFmpeg when the engine has it.
    std::string demuxError;
    try {
      video.file = std::make_unique<media::MediaFile>(path);
      video.movie = media::demuxMovie(*video.file);
    } catch (const std::exception& problem) {
      demuxError = problem.what();
    }
    if (demuxError.empty() && media::isHapFourcc(video.movie.fourcc)) video.codec = "hap";
    else if (demuxError.empty() && media::isDxvFourcc(video.movie.fourcc)) video.codec = "dxv";
    else {
#ifdef PRISM_HAS_FFMPEG
      video.file.reset();
      video.ffmpeg = std::make_shared<media::FfmpegVideo>(path, hardware);
      video.movie = video.ffmpeg->movie();
      video.codec = "ffmpeg:" + video.ffmpeg->codec();
      video.hasAlpha = video.ffmpeg->hasAlpha();
      video.prefetch = std::make_unique<media::FramePrefetcher>([decoder = video.ffmpeg](std::size_t index) { return decoder->decode(index); }, video.movie.count);
      return video;
#else
      if (!demuxError.empty()) throw media::MediaError(demuxError);
      throw media::MediaError("The " + video.movie.fourcc + " codec needs FFmpeg decoding, which this engine was built without.");
#endif
    }
    if (!video.movie.width || !video.movie.height) throw media::MediaError("The video track has no frame size.");
    if (video.codec == "hap") {
      video.hasAlpha = media::hapHasAlpha(video.movie.fourcc);
    } else {
      // DXV declares its texture format per frame; the first frame represents the file.
      const std::string format = media::dxvFormat(video.file->read(video.movie.offsets[0], std::min<std::uint32_t>(16, video.movie.sizes[0])));
      if (format.empty()) throw media::MediaError("This DXV version is not supported.");
      video.hasAlpha = media::dxvHasAlpha(format);
    }
    // Frames decode on the prefetch worker; file reads are serialized because
    // test rendering may decode on this thread too.
    auto lock = std::make_shared<std::mutex>();
    media::MediaFile* file = video.file.get();
    video.prefetch = std::make_unique<media::FramePrefetcher>(
        [file, lock, movie = video.movie, codec = video.codec](std::size_t index) {
          std::vector<std::uint8_t> bytes;
          {
            std::lock_guard guard(*lock);
            bytes = file->read(movie.offsets[index], movie.sizes[index]);
          }
          if (bytes.size() != movie.sizes[index]) throw media::MediaError("The media file ended before this frame.");
          return codec == "dxv" ? media::decodeDxvFrame(bytes, movie.width, movie.height) : media::decodeHapFrame(bytes, movie.width, movie.height);
        },
        video.movie.count);
  } catch (const std::exception& problem) {
    video.failed = true;
    video.error = problem.what();
    video.prefetch.reset();
    video.file.reset();
  }
  return video;
}

json::Value Compositor::prepareVideo(const std::string& id, const std::string& path) {
  Video* video = openVideo(id, path);
  if (opening("v" + id + "\n" + path)) return {};
  if (!video) throw std::runtime_error(videos_[id].error);
  return json::Object{{"nativeWidth", static_cast<double>(video->movie.width)}, {"nativeHeight", static_cast<double>(video->movie.height)},
                      {"frames", static_cast<double>(video->movie.count)}, {"duration", video->movie.duration}, {"frameRate", video->movie.frameRate},
                      {"codec", video->codec}, {"fourcc", video->movie.fourcc}, {"hasAlpha", video->hasAlpha},
#ifdef PRISM_HAS_FFMPEG
                      {"hardware", video->ffmpeg && video->ffmpeg->hardware()},
#endif
  };
}

// _syncGpu() and _uploadGpu(): the frame for the transport time, decoded and
// converted when it changes, then drawn like any video upload.
gpu::Texture* Compositor::videoSource(const json::Value& clip, double time, double position) {
  if (number(get(clip, "sequenceFps"), 0) > 0) return sequenceSource(clip, time, position);
  const std::string path = string(clip, "path");
  if (path.empty()) { report("media:no-path"); return nullptr; }
  Video* video = openVideo(string(clip, "id"), path);
  if (!video) return nullptr;
  const media::Movie& movie = video->movie;
  const double duration = movie.duration, timelineDuration = number(get(clip, "duration"), duration), end = std::max(0.0, duration - 1e-6);
  const double wanted = std::isfinite(time) ? time : position * timelineDuration;
  video->wantIndex = media::frameAt(movie.times, movie.count, std::clamp(wanted, 0.0, end));
  // _syncGpu(): prefetch along the playback direction while the clip moves;
  // at high speed only every step-th frame (per 60 Hz render) is wanted.
  const Voice* voice = currentVoice_;
  const json::Value* projectPaused = get(project_, "paused");
  const double rate = std::abs(voice && voice->hasRate ? voice->rate : number(get(clip, "speed"), 1));
  const bool moving = !truthy(projectPaused) && !truthy(get(clip, "paused")) && (!voice || voice->playing) && number(get(clip, "direction"), 1) != 0 && rate > 0;
  const auto frameOf = [&](double seconds) { return static_cast<std::size_t>(media::frameAt(movie.times, movie.count, std::clamp(seconds, 0.0, end))); };
  const std::size_t first = frameOf(number(get(clip, "inPoint"), 0) * timelineDuration), last = frameOf(number(get(clip, "outPoint"), 1) * timelineDuration - 1e-6);
  const int direction = voice && voice->direction < 0 ? -1 : 1;
  video->paused = !moving;
  const std::string loop = string(clip, "loop", "loop");
  // Backwards, FFmpeg movies come a stretch at a time: enough frames wait to
  // cover the decoding of the next one.
  std::size_t ahead = 6;
#ifdef PRISM_HAS_FFMPEG
  if (video->ffmpeg && direction < 0) ahead = std::max<std::size_t>(ahead, std::min<std::size_t>(video->ffmpeg->backwardFrames(), 45));
#endif
  video->prefetch->request({static_cast<std::size_t>(video->wantIndex), direction, std::max<std::size_t>(1, static_cast<std::size_t>(std::floor(rate * movie.frameRate / 60))),
                            moving ? ahead : 0u, first, std::max(first, last), loop.empty() || loop == "loop"});
  if (const std::string failure = video->prefetch->takeError(); !failure.empty()) report("media:" + path + ": cannot decode: " + failure);
  // The wanted frame when decoded; test rendering decodes it now, live
  // rendering keeps showing the frame the playhead passed most recently.
  std::shared_ptr<const media::VideoFrame> decoded = video->prefetch->frame(static_cast<std::size_t>(video->wantIndex));
  std::int64_t showIndex = video->wantIndex;
  if (!decoded && asyncCompile_) {
    showIndex = video->prefetch->closest(static_cast<std::size_t>(video->wantIndex), direction, video->presented);
    if (showIndex >= 0 && showIndex != video->presented) decoded = video->prefetch->frame(static_cast<std::size_t>(showIndex));
    if (showIndex < 0 && !video->texture) return nullptr;  // nothing decoded yet
  }
  if (showIndex >= 0 && (showIndex != video->presented || !video->texture)) {
    try {
      const auto index = static_cast<std::size_t>(showIndex);
      if (!decoded) decoded = video->prefetch->decodeNow(index);
      const media::VideoFrame& frame = *decoded;
      if (frame.layout == "raw-rgba") {
        // An FFmpeg frame: RGBA pixels straight into the video texture.
        device_.fill(video->texture, movie.width, movie.height, frame.planes[0].data.data());
        video->presented = showIndex;
        video->prefetch->presented(index);
        video->currentTime = movie.times[index];
        return drawMedia(clip, *video->texture, movie.width, movie.height, video->hasAlpha);
      }
      if (frame.layout == "yuv") {
        // An FFmpeg frame as the codec has it: its planes, kept for the next one.
        std::string shape;
        for (const media::Plane& plane : frame.planes) shape += plane.format + std::to_string(plane.width) + "x" + std::to_string(plane.height) + ";";
        if (shape != video->shape) { video->planes.clear(); video->shape = shape; }
        for (std::size_t k = 0; k < frame.planes.size(); ++k) {
          const media::Plane& plane = frame.planes[k];
          if (k < video->planes.size()) device_.updatePlane(*video->planes[k], plane.data.data());
          else video->planes.push_back(device_.createPlane(plane.format, plane.width, plane.height, plane.data.data()));
        }
        if (!video->texture || video->texture->width() != movie.width || video->texture->height() != movie.height) video->texture = device_.createTexture(movie.width, movie.height);
        const auto row = [&](std::size_t at) { return std::vector<double>(frame.yuv.begin() + static_cast<std::ptrdiff_t>(4 * at), frame.yuv.begin() + static_cast<std::ptrdiff_t>(4 * at + 4)); };
        device_.draw(program("video-yuv", kYuvFragment), *video->texture, {{"uPairs", {frame.planes.size() == 2 ? 1.0 : 0.0}}, {"uShift", frame.shift}, {"uRed", row(0)}, {"uGreen", row(1)}, {"uBlue", row(2)}},
                     {{"uLuma", video->planes[0].get()}, {"uChroma", video->planes[1].get()}, {"uChromaR", video->planes.back().get()}});
        video->presented = showIndex;
        video->prefetch->presented(index);
        video->currentTime = movie.times[index];
        return drawMedia(clip, *video->texture, movie.width, movie.height, video->hasAlpha);
      }
      std::string shape;
      for (const media::Plane& plane : frame.planes) shape += plane.format + std::to_string(plane.width) + "x" + std::to_string(plane.height) + ":" + std::to_string(plane.data.size()) + ";";
      if (shape != video->shape) { video->planes.clear(); video->shape = shape; }
      for (std::size_t k = 0; k < frame.planes.size(); ++k) {
        const media::Plane& plane = frame.planes[k];
        if (k < video->planes.size()) device_.updateCompressed(*video->planes[k], plane.data.data());
        else video->planes.push_back(device_.createCompressedTexture(plane.format, plane.width, plane.height, plane.data.data(), plane.data.size()));
      }
      static const std::map<std::string, int> layouts{{"rgba", 0}, {"rgb", 1}, {"ycocg", 2}, {"ycocg-alpha", 3}, {"matte", 4}, {"rgba-premultiplied", 5}, {"ycocg-planar", 6}, {"ycocg-planar-alpha", 7}};
      if (!video->texture || video->texture->width() != movie.width || video->texture->height() != movie.height) video->texture = device_.createTexture(movie.width, movie.height);
      gpu::UniformValues uniforms{{"uLayout", {static_cast<double>(layouts.count(frame.layout) ? layouts.at(frame.layout) : 0)}}};
      gpu::TextureBindings textures;
      for (int k = 0; k < 4; ++k) {
        const std::size_t at = std::min<std::size_t>(static_cast<std::size_t>(k), frame.planes.size() - 1);
        const media::Plane& plane = frame.planes[at];
        textures["uPlane" + std::to_string(k)] = video->planes[at].get();
        uniforms["uScale" + std::to_string(k)] = {static_cast<double>(plane.extentWidth) / plane.width, static_cast<double>(plane.extentHeight) / plane.height};
      }
      device_.draw(program("gpu-video", catalog_.pass("gpuVideo")), *video->texture, uniforms, textures);
      video->presented = showIndex;
      video->prefetch->presented(index);
      video->currentTime = movie.times[index];
    } catch (const std::exception& problem) {
      video->failed = true;
      video->error = problem.what();
      report("media:" + path + ": cannot decode: " + video->error);
      return nullptr;
    }
  }
  // _source() for media: the SOURCE pass, then the fit size for the transform.
  return drawMedia(clip, *video->texture, movie.width, movie.height, video->hasAlpha);
}

Compositor::Sequence* Compositor::openSequence(const std::string& id, const std::string& path, double fps) {
  touchMedia('s', id, id);
  Sequence& sequence = sequences_[id];
  if (sequence.path == path && sequence.fps == fps && (sequence.frames.count || sequence.failed)) return sequence.failed ? nullptr : &sequence;
  const std::shared_ptr<Sequence> loaded = opened<Sequence>("s" + id + "\n" + path + "\n" + std::to_string(fps), [path, fps] {
  Sequence sequence;
  sequence.path = path;
  sequence.fps = fps;
  try {
    const auto found = media::findImageSequence(path);
    if (!found) throw media::DecodeError("No numbered image sequence was found next to this frame.");
    sequence.frames = *found;
    // The first frame gives the size and alpha, like the prepared copy's probe.
    const media::Image first = media::decodeImage(sequence.frames.framePath(0));
    sequence.width = first.width;
    sequence.height = first.height;
    sequence.hasAlpha = first.hasAlpha;
    // Pictures decode on a worker, like a movie's frames.
    sequence.prefetch = std::make_unique<media::FramePrefetcher>([frames = sequence.frames](std::size_t index) {
      const std::string file = frames.framePath(static_cast<std::uint32_t>(index));
      try {
        const media::Image decoded = media::decodeImage(file);
        const std::size_t row = static_cast<std::size_t>(decoded.width) * 4;
        media::Plane plane;
        plane.format = "rgba8";
        plane.width = plane.extentWidth = decoded.width;
        plane.height = plane.extentHeight = decoded.height;
        plane.data.resize(decoded.rgba.size());
        for (std::uint32_t y = 0; y < decoded.height; ++y) std::copy_n(decoded.rgba.data() + row * (decoded.height - 1 - y), row, plane.data.data() + row * y);
        media::VideoFrame frame;
        frame.layout = "raw-rgba";
        frame.planes.push_back(std::move(plane));
        return frame;
      } catch (const std::exception& problem) {
        throw media::DecodeError(file + ": " + problem.what());
      }
    }, sequence.frames.count);
  } catch (const std::exception& problem) {
    sequence.failed = true;
    sequence.error = problem.what();
  }
  return sequence;
  });
  if (!loaded) return nullptr;
  struct Prune { Compositor& self; std::string group; ~Prune() { self.pruneMedia(group); } } prune{*this, id};
  retire(std::move(sequence.prefetch));
  sequence = std::move(*loaded);
  if (sequence.failed) { report("media:" + path + ": " + sequence.error); return nullptr; }
  return &sequence;
}

json::Value Compositor::prepareSequence(const std::string& id, const std::string& path, double fps) {
  Sequence* sequence = openSequence(id, path, fps);
  if (opening("s" + id + "\n" + path + "\n" + std::to_string(fps))) return {};
  if (!sequence) throw std::runtime_error(sequences_[id].error);
  return json::Object{{"nativeWidth", static_cast<double>(sequence->width)}, {"nativeHeight", static_cast<double>(sequence->height)}, {"hasAlpha", sequence->hasAlpha},
                      {"frames", static_cast<double>(sequence->frames.count)}, {"duration", sequence->frames.count / fps}, {"frameRate", fps}};
}

// An image-sequence clip: frame floor(time * fps) of the run, decoded when it
// changes. Frames that fail to decode keep the last good one on screen.
gpu::Texture* Compositor::sequenceSource(const json::Value& clip, double time, double position) {
  const std::string path = string(clip, "path");
  if (path.empty()) { report("media:no-path"); return nullptr; }
  const double fps = number(get(clip, "sequenceFps"), 0);
  Sequence* sequence = openSequence(string(clip, "id"), path, fps);
  if (!sequence) return nullptr;
  const double duration = sequence->frames.count / fps, timelineDuration = number(get(clip, "duration"), duration);
  const double wanted = std::clamp(std::isfinite(time) ? time : position * timelineDuration, 0.0, std::max(0.0, duration - 1e-6));
  sequence->wantIndex = std::min<std::int64_t>(static_cast<std::int64_t>(std::floor(wanted * fps + 1e-6)), static_cast<std::int64_t>(sequence->frames.count) - 1);
  const Voice* voice = currentVoice_;
  const double rate = std::abs(voice && voice->hasRate ? voice->rate : number(get(clip, "speed"), 1));
  const bool moving = !truthy(get(project_, "paused")) && !truthy(get(clip, "paused")) && (!voice || voice->playing) && number(get(clip, "direction"), 1) != 0 && rate > 0;
  const int direction = voice && voice->direction < 0 ? -1 : 1;
  const auto frameOf = [&](double seconds) { return static_cast<std::size_t>(std::clamp(std::floor(seconds * fps + 1e-6), 0.0, static_cast<double>(sequence->frames.count) - 1)); };
  const std::size_t first = frameOf(number(get(clip, "inPoint"), 0) * timelineDuration), last = frameOf(number(get(clip, "outPoint"), 1) * timelineDuration - 1e-6);
  const std::string loop = string(clip, "loop", "loop");
  if (asyncCompile_)  // test rendering decodes what it draws, nothing else
    sequence->prefetch->request({static_cast<std::size_t>(sequence->wantIndex), direction, std::max<std::size_t>(1, static_cast<std::size_t>(std::floor(rate * fps / 60))), moving ? 6u : 0u, first, std::max(first, last), loop.empty() || loop == "loop"});
  if (const std::string failure = sequence->prefetch->takeError(); !failure.empty()) report("media:" + failure);
  std::shared_ptr<const media::VideoFrame> decoded = sequence->prefetch->frame(static_cast<std::size_t>(sequence->wantIndex));
  std::int64_t showIndex = sequence->wantIndex;
  if (!decoded && asyncCompile_) {
    showIndex = sequence->prefetch->closest(static_cast<std::size_t>(sequence->wantIndex), direction, sequence->presented);
    if (showIndex >= 0 && showIndex != sequence->presented) decoded = sequence->prefetch->frame(static_cast<std::size_t>(showIndex));
    if (!decoded && !sequence->texture) return nullptr;  // nothing decoded yet
  }
  if (showIndex != sequence->presented || !sequence->texture) {
    try {
      if (!decoded) decoded = sequence->prefetch->decodeNow(static_cast<std::size_t>(showIndex));
      const media::Plane& picture = decoded->planes[0];
      device_.fill(sequence->texture, picture.width, picture.height, picture.data.data());
      sequence->width = picture.width;
      sequence->height = picture.height;
      sequence->presented = showIndex;
      sequence->prefetch->presented(static_cast<std::size_t>(showIndex));
    } catch (const std::exception& problem) {
      report(std::string("media:") + problem.what());
      if (!sequence->texture) return nullptr;
    }
  }
  return drawMedia(clip, *sequence->texture, sequence->width, sequence->height, sequence->hasAlpha);
}

// _canvasSource(): the canvas (straight alpha, top row first) uploaded flipped
// and drawn through the SOURCE pass like an image.
gpu::Texture* Compositor::canvasSource(const json::Value& clip, const SourceDefinition& definition, double time) {
  CanvasSource& source = canvasSources_[string(clip, "id")];
  try {
    if (!source.animator) source.animator = std::make_unique<media::TextAnimator>(definition);
  } catch (const std::exception& problem) {
    report(std::string("source:text-animator: ") + problem.what());
    return nullptr;
  }
  source.used = frameIndex_;
  // _sourceParams(): the clip colour is the source's colour parameter.
  json::Object merged;
  if (const json::Value* params = get(clip, "params"); params && params->isObject()) merged = params->asObject();
  const std::string color = string(clip, "color");
  if (color.size() == 7 && color[0] == '#') merged["color"] = color;
  const json::Value params(merged);
  const std::vector<std::uint8_t>* pixels = nullptr;
  try {
    pixels = &source.animator->render(&params, time, width_, height_);
  } catch (const std::exception& problem) {
    report(std::string("source:text-animator: ") + problem.what());
    return nullptr;
  }
  const std::size_t row = static_cast<std::size_t>(width_) * 4;
  std::vector<std::uint8_t> flipped(pixels->size());
  for (std::uint32_t y = 0; y < height_; ++y) std::copy_n(pixels->data() + row * (height_ - 1 - y), row, flipped.data() + row * y);
  device_.fill(source.texture, width_, height_, flipped.data());
  const bool red = !isFalse(get(clip, "red")), green = !isFalse(get(clip, "green")), blue = !isFalse(get(clip, "blue"));
  device_.draw(program("source", catalog_.pass("source")), *targets_[0],
               {{"uSource", {0}}, {"uTime", {0}}, {"uColor", {0, 0, 0}}, {"uFit", {1, 1}}, {"uAspect", {static_cast<double>(width_) / height_}},
                {"uChannels", {red ? 1.0 : 0.0, green ? 1.0 : 0.0, blue ? 1.0 : 0.0}}, {"uIgnoreAlpha", {0}}},
               {{"uImage", source.texture.get()}});
  fullFrame(targets_[0].get());
  return targets_[0].get();
}

// _mask(): the owner's mask image cuts its input by luminance (red) or, for
// images with transparency, by alpha; stretched over the frame.
gpu::Texture* Compositor::mask(gpu::Texture* input, const json::Value& owner, const char* scope) {
  const json::Value* settings = get(owner, "mask");
  if (!settings || !settings->isObject() || isFalse(get(*settings, "enabled"))) return input;
  const std::string path = string(*settings, "path");
  if (path.empty()) { report(std::string("media:no-path:mask:") + scope); return input; }
  const MediaImage* entry = image("mask:" + string(*settings, "id"), path);
  if (!entry) return input;
  gpu::Texture* target = input == targets_[0].get() ? targets_[1].get() : targets_[0].get();
  device_.draw(program("mask", catalog_.pass("mask")), *target,
               {{"uAlpha", {entry->hasAlpha ? 1.0 : 0.0}}, {"uInvert", {truthy(get(*settings, "invert")) ? 1.0 : 0.0}}, {"uLuma", {0}}},
               {{"uImage", input}, {"uMask", entry->texture.get()}});
  sizes_[target] = sizeOf(input);
  return target;
}

json::Value Compositor::state() const {
  json::Array feedback;
  for (const auto& [id, texture] : feedback_) { (void)texture; feedback.push_back(id); }
  json::Object clocks;
  for (const auto& [key, clock] : clocks_) clocks[key] = json::Object{{"time", clock.time}};
  json::Array cached;
  for (const auto& [id, texture] : cache_) { (void)texture; cached.push_back(id); }
  json::Object videos;
  json::Object gifs;
  for (const auto& [key, gif] : gifs_) {
    if (!gif.animation) continue;
    json::Array frames;
    for (std::size_t index : gif.animation->cachedFrames()) frames.push_back(static_cast<double>(index));
    gifs[key] = json::Object{{"clipId", gif.clipId}, {"currentIndex", static_cast<double>(gif.uploaded)}, {"frames", frames}, {"duration", gif.animation->duration()},
                             {"width", static_cast<double>(gif.animation->width())}, {"height", static_cast<double>(gif.animation->height())}};
  }
  json::Object sequences;
  for (const auto& [id, sequence] : sequences_)
    sequences[id] = json::Object{{"presented", static_cast<double>(sequence.presented)}, {"wantIndex", static_cast<double>(sequence.wantIndex)}, {"frames", static_cast<double>(sequence.frames.count)},
                                 {"start", static_cast<double>(sequence.frames.start)}, {"failed", sequence.failed}, {"hasAlpha", sequence.hasAlpha}};
  for (const auto& [id, video] : videos_) videos[id] = json::Object{{"presented", static_cast<double>(video.presented)}, {"wantIndex", static_cast<double>(video.wantIndex)}, {"currentTime", video.currentTime}, {"failed", video.failed}, {"hasAlpha", video.hasAlpha}, {"paused", video.paused},
                                     {"wanted", [&] { json::Array out; if (video.prefetch) for (std::size_t index : video.prefetch->wanted()) out.push_back(static_cast<double>(index)); return out; }()},
                                     {"decoded", [&] { json::Array out; if (video.prefetch) for (std::size_t index : video.prefetch->decodedFrames()) out.push_back(static_cast<double>(index)); return out; }()},
                                     {"width", static_cast<double>(video.movie.width)}, {"height", static_cast<double>(video.movie.height)}, {"duration", video.movie.duration}};
  json::Object canvas;
  for (const auto& [id, source] : canvasSources_) canvas[id] = json::Object{{"layoutCount", static_cast<double>(source.animator ? source.animator->layoutCount() : 0)}};
  return json::Object{{"feedback", feedback}, {"generatorClocks", clocks}, {"layerCache", cached}, {"media", static_cast<double>(mediaCount())}, {"images", [&] { json::Array keys; for (const auto& [key, entry] : images_) { (void)entry; keys.push_back(key); } return keys; }()}, {"openings", static_cast<double>(openings_.size())}, {"mediaLimit", static_cast<double>(maxMedia_)}, {"canvasSources", canvas}, {"videos", videos}, {"gifs", gifs}, {"sequences", sequences}};
}

// _routerSource(): the composition below this layer, or the cached output of
// another layer or group (from this frame if it rendered already, else the
// last frame), with that layer's opacity and bypass/solo unless switched off.
gpu::Texture* Compositor::routerSource(const json::Value& clip) {
  const json::Value* params = get(clip, "params");
  const std::string input = params ? string(*params, "input", "below") : "below";
  std::string id = input;
  for (const char* prefix : {"layer:", "group:"}) if (id.rfind(prefix, 0) == 0) id = id.substr(std::string(prefix).size());
  const gpu::Texture* routed = nullptr;
  if (input == "below") routed = routerBase_;
  else if (const auto found = cache_.find(id); found != cache_.end()) routed = found->second.get();
  if (!routed) return nullptr;
  const json::Value* routedFrom = nullptr;
  if (input != "below") {
    for (const char* list : {"layers", "groups"}) {
      if (const json::Value* items = get(project_, list); items && items->isArray() && !routedFrom) {
        for (const auto& item : items->asArray()) if (string(item, "id") == id) { routedFrom = &item; break; }
      }
    }
  }
  if (routedFrom && !(params && isFalse(get(*params, "inputBypass"))) && (truthy(get(*routedFrom, "bypass")) || !itemVisible(*routedFrom))) return nullptr;
  const double opacity = routedFrom && !(params && isFalse(get(*params, "inputOpacity"))) ? clamp01(get(*routedFrom, "opacity"), 1) * clamp01(get(*routedFrom, "av"), 1) : 1;
  copy(*routed, *targets_[0], opacity);
  fullFrame(targets_[0].get());
  return targets_[0].get();
}

// layerVisible(): layers by the frame's visibility rule; groups by their own
// bypass and solo.
bool Compositor::itemVisible(const json::Value& item) const {
  if (get(item, "clips")) return visible_ ? visible_(item) : true;
  return !truthy(get(item, "bypass")) && (!hasSolo_ || truthy(get(item, "solo")));
}

void Compositor::cacheOutput(const std::string& id, const gpu::Texture& input) {
  auto& target = cache_[id];
  if (!target || target->width() != width_ || target->height() != height_) target = device_.createTexture(width_, height_);
  copy(input, *target, 1);
  cacheUsed_[id] = frameIndex_;
}

double Compositor::generatorTime(const Voice& voice, double now) {
  if (!voice.hasRate) return voice.time;
  const std::string key = !voice.voiceId.empty() ? voice.voiceId : voice.clipId;
  auto [found, created] = clocks_.try_emplace(key);
  Clock& clock = found->second;
  if (created) { clock.time = voice.time; clock.last = now; }
  const double elapsed = std::min(1.0, std::max(0.0, now - clock.last));
  clock.time += elapsed * voice.rate * (voice.direction < 0 ? -1 : 1);
  clock.last = now;
  clock.used = frameIndex_;
  return clock.time;
}

const gpu::Texture* Compositor::clipPicture(const std::string& clipId, double time, double now) {
  const json::Value* layers = get(project_, "layers");
  if (!layers || !layers->isArray()) return nullptr;
  for (const json::Value& layer : layers->asArray()) {
    const json::Value* decks = get(layer, "clips");
    if (!decks || !decks->isObject()) continue;
    for (const auto& [deck, row] : decks->asObject()) {
      if (!row.isArray()) continue;
      for (const json::Value& clip : row.asArray()) {
        if (!clip.isObject() || string(clip, "id") != clipId) continue;
        struct ClearVoice { const Voice*& voice; ~ClearVoice() { voice = nullptr; } } clearVoice{currentVoice_};
        Voice voice;
        voice.layer = &layer;
        voice.clip = &clip;
        voice.clipId = clipId;
        voice.voiceId = clipId;
        voice.time = time;
        voice.hasTime = true;
        const double duration = number(get(clip, "duration"), 1);
        voice.position = duration > 0 ? std::clamp(time / duration, 0.0, 1.0) : 0;
        currentPosition_ = voice.position;
        currentVoiceKey_ = clipId;
        currentVoice_ = &voice;
        gpu::Texture* picture = source(clip, time);
        if (!picture) return nullptr;
        picture = process(picture, clip, "clip");
        if (!clipPicture_ || clipPicture_->width() != width_ || clipPicture_->height() != height_) clipPicture_ = device_.createTexture(width_, height_);
        copy(*picture, *clipPicture_, 1);
        (void)now;
        return clipPicture_.get();
      }
    }
  }
  return nullptr;
}

const gpu::Texture* Compositor::idlePicture(const std::string& clipId, double seconds) {
  const auto found = clips_.find(clipId);
  if (found == clips_.end()) return nullptr;
  const json::Value& clip = *found->second;
  const double duration = std::max(0.01, number(get(clip, "duration"), 1)), in = number(get(clip, "inPoint"), 0), out = std::max(in + 0.001, number(get(clip, "outPoint"), 1));
  return clipPicture(clipId, (in + std::fmod(seconds / duration, out - in)) * duration, now_);
}

const gpu::Texture* Compositor::effectPicture(const json::Value& effect) {
  if (!output() || !effect.isObject()) return nullptr;
  for (auto* texture : {&clipPicture_, &effectInput_})
    if (!*texture || (*texture)->width() != width_ || (*texture)->height() != height_) *texture = device_.createTexture(width_, height_);
  copy(*output(), *effectInput_, 1);
  const json::Value owner = json::Object{{"id", "effect-preview"}, {"effects", json::Array{effect}}};
  gpu::Texture* picture = process(effectInput_.get(), owner, "composition");
  copy(*picture, *clipPicture_, 1);
  return clipPicture_.get();
}

gpu::Texture* Compositor::renderLayer(const json::Value& layer, const std::vector<Voice>& voices, double now) {
  struct ClearVoice { const Voice*& voice; ~ClearVoice() { voice = nullptr; } } clearVoice{currentVoice_};  // only valid while its voice renders
  gpu::Texture* layerTarget = targets_[2].get();
  device_.clear(*layerTarget);
  // Layer width and height are content-size overrides: every source is
  // normalized before mixing, so transitions do not jump.
  const bool normalizeDimensions = truthy(get(layer, "widthEnabled")) || truthy(get(layer, "heightEnabled"));
  bool drawn = false;
  for (const Voice& voice : voices) {
    const json::Value& clip = *voice.clip;
    const bool generated = string(clip, "kind") == "source";
    currentPosition_ = voice.position;
    currentVoiceKey_ = !voice.voiceId.empty() ? voice.voiceId : voice.clipId;
    currentVoice_ = &voice;
    gpu::Texture* processed = source(clip, generated ? generatorTime(voice, now) : voice.hasTime ? voice.time : std::nan(""));
    if (!processed) continue;
    processed = process(processed, clip, "clip");
    if (voice.clipId == watch_ && !watch_.empty()) {
      if (!watched_ || watched_->width() != width_ || watched_->height() != height_) watched_ = device_.createTexture(width_, height_);
      copy(*processed, *watched_, 1);
      watchedFrame_ = frameIndex_;
    }
    if (normalizeDimensions) processed = transform(processed, transformOf(layer, true), "layer");
    if (voice.transitioning && voice.incoming) {
      const json::Value* clipOpacity = get(clip, "opacity");
      if (clipOpacity && !clipOpacity->isNull() && !(clipOpacity->isNumber() && clipOpacity->asNumber() == 1)) {
        gpu::Texture* faded = processed == targets_[0].get() ? targets_[1].get() : targets_[0].get();
        copy(*processed, *faded, clamp01(clipOpacity, 1));
        processed = faded;
      }
      gpu::Texture* blended = processed == targets_[0].get() ? targets_[1].get() : targets_[0].get();
      composite(*layerTarget, *processed, *blended, voice.transitionMode.empty() ? "alpha" : voice.transitionMode, std::min(1.0, std::max(0.0, voice.transitionProgress)), now, true);
      copy(*blended, *layerTarget, 1);
    } else {
      const double weight = voice.transitioning ? 1 : std::min(1.0, std::max(0.0, voice.weight));
      copy(*processed, *layerTarget, weight * clamp01(get(clip, "opacity"), 1), false, true);
    }
    drawn = true;
  }
  if (!drawn) return nullptr;
  return process(layerTarget, layer, "layer", normalizeDimensions);
}

gpu::Texture* Compositor::mixLayer(gpu::Texture* base, gpu::Texture* processed, gpu::Texture* next, const json::Value& layer, double now) {
  const double opacity = clamp01(get(layer, "opacity"), 1) * clamp01(get(layer, "av"), 1);
  const std::string maskMode = string(layer, "maskMode");
  if (!maskMode.empty() && maskMode != "none") {
    // Mask layer (manual p. 39): its luminance or alpha cuts the layers below.
    gpu::Texture* masked = next;
    if (opacity < 1) masked = (processed == targets_[0].get() || base == targets_[0].get()) ? targets_[1].get() : targets_[0].get();
    device_.draw(program("mask", catalog_.pass("mask")), *masked,
                 {{"uAlpha", {maskMode.rfind("alpha", 0) == 0 ? 1.0 : 0.0}},
                  {"uInvert", {maskMode.size() >= 6 && maskMode.compare(maskMode.size() - 6, 6, "invert") == 0 ? 1.0 : 0.0}}, {"uLuma", {1.0}}},
                 {{"uImage", base}, {"uMask", processed}});
    if (opacity < 1) composite(*base, *masked, *next, "normal", opacity, now, true);
    return next;
  }
  composite(*base, *processed, *next, string(layer, "blend", "normal"), opacity, now);
  return next;
}

gpu::Texture* Compositor::renderUnit(const Unit& unit, gpu::Texture* base, Pair pair, const std::map<std::string, std::vector<Voice>>& byLayer, double now) {
  auto swap = [&](gpu::Texture* current) { return current == pair.first ? pair.second : pair.first; };
  auto voicesOf = [&](const json::Value& layer) -> const std::vector<Voice>* {
    const auto found = byLayer.find(string(layer, "id"));
    return found != byLayer.end() && !found->second.empty() ? &found->second : nullptr;
  };
  if (!unit.group) {
    const json::Value& layer = *unit.layers[0];
    routerBase_ = base;
    const auto* voices = voicesOf(layer);
    gpu::Texture* processed = voices ? renderLayer(layer, *voices, now) : nullptr;
    if (!processed) return base;
    if (cached_.count(string(layer, "id"))) cacheOutput(string(layer, "id"), *processed);
    return mixLayer(base, processed, swap(base), layer, now);
  }
  gpu::Texture* accumulated = targets_[6].get();
  device_.clear(*accumulated);
  bool drawn = false;
  for (const json::Value* layer : unit.layers) {
    routerBase_ = accumulated;
    const auto* voices = voicesOf(*layer);
    gpu::Texture* processed = voices ? renderLayer(*layer, *voices, now) : nullptr;
    if (!processed) continue;
    accumulated = mixLayer(accumulated, processed, accumulated == targets_[6].get() ? targets_[7].get() : targets_[6].get(), *layer, now);
    if (cached_.count(string(*layer, "id"))) cacheOutput(string(*layer, "id"), *processed);
    drawn = true;
  }
  if (!drawn) return base;
  gpu::Texture* processedGroup = process(accumulated, *unit.group, "layer");
  if (cached_.count(string(*unit.group, "id"))) cacheOutput(string(*unit.group, "id"), *processedGroup);
  gpu::Texture* next = swap(base);
  composite(*base, *processedGroup, *next, string(*unit.group, "blend", "normal"), clamp01(get(*unit.group, "opacity"), 1), now);
  return next;
}

gpu::Texture* Compositor::renderBuses(const std::vector<Unit>& units, double now, const std::map<std::string, std::vector<Voice>>& byLayer) {
  gpu::Texture *a = bus_[0].get(), *b = bus_[2].get();
  device_.clear(*a);
  device_.clear(*b);
  bool drawn = false;
  for (const Unit& unit : units) {
    if (unit.bus == 'A') { gpu::Texture* next = renderUnit(unit, a, {bus_[0].get(), bus_[1].get()}, byLayer, now); drawn = drawn || next != a; a = next; }
    else { gpu::Texture* next = renderUnit(unit, b, {bus_[2].get(), bus_[3].get()}, byLayer, now); drawn = drawn || next != b; b = next; }
  }
  if (!drawn) return nullptr;
  const double crossfader = clamp01(get(project_, "crossfader"), 0.5);
  const std::string curve = string(project_, "crossfaderCurve", "overlap");
  const std::string blend = string(project_, "crossfaderBlend", "normal");
  gpu::Texture* mixed = a == bus_[0].get() ? bus_[1].get() : bus_[0].get();
  if (curve == "linear" && blend.rfind("isf:", 0) != 0 && catalog_.blendIndex(blend) == catalog_.blendIndex("normal")) {
    composite(*a, *b, *mixed, "normal", crossfader, now, true);
    return mixed;
  }
  // _scratch(): a target that is neither input.
  gpu::Texture* scaled = targets_[0].get();
  copy(*a, *scaled, crossfadeGain('A', crossfader, curve));
  composite(*scaled, *b, *mixed, blend, crossfadeGain('B', crossfader, curve), now);
  return mixed;
}

json::Value Compositor::prepareAudio(const std::string& path) {
#ifdef PRISM_HAS_FFMPEG
  const double duration = audio::AudioTrack::probe(path);
  AudioEntry& entry = audio_[path];
  entry.failed = false;  // the file may have been fixed since
  audioTrack(path);
  json::Object info{{"nativeWidth", 0}, {"nativeHeight", 0}, {"hasAlpha", false}, {"hasAudio", true}};
  if (duration > 0) info["duration"] = duration;
  return info;
#else
  throw std::runtime_error("Cannot play " + path + ": this engine was built without FFmpeg.");
#endif
}

// A clip's audio track: decoded on a worker in live rendering (silent until
// ready), on the spot in test rendering, as video frames are.
const audio::AudioTrack* Compositor::audioTrack(const std::string& path) {
#ifdef PRISM_HAS_FFMPEG
  AudioEntry& entry = audio_[path];
  if (entry.track) return entry.track.get();
  if (entry.failed) return nullptr;
  if (!entry.pending.valid()) {
    entry.pending = std::async(std::launch::async, [path]() -> std::shared_ptr<const audio::AudioTrack> {
      return std::make_shared<const audio::AudioTrack>(audio::AudioTrack::load(path));
    });
  }
  if (asyncCompile_ && entry.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
  try {
    entry.track = entry.pending.get();
  } catch (const std::exception& problem) {
    entry.failed = true;
    // A movie without a soundtrack is not an error.
    if (std::string(problem.what()).find("no audio stream") == std::string::npos) report("audio:" + path + ": " + problem.what());
    return nullptr;
  }
  return entry.track.get();
#else
  (void)path;
  return nullptr;
#endif
}

std::vector<audio::EffectUpdate> audioEffectUpdates(const Catalog& catalog, const json::Value* list) {
  std::vector<audio::EffectUpdate> out;
  if (!list || !list->isArray()) return out;
  for (const json::Value& item : list->asArray()) {
    audio::EffectUpdate effect;
    effect.id = string(item, "id");
    effect.type = string(item, "type");
    const std::vector<Param>* params = catalog.audioEffect(effect.type);
    if (effect.id.empty() || !params) continue;
    effect.enabled = !isFalse(get(item, "enabled"));
    const json::Value* stored = get(item, "params");
    for (const Param& param : *params) {
      const std::vector<double> value = paramUniform(param, stored ? get(*stored, param.key.c_str()) : nullptr);
      if (!value.empty()) effect.params[param.key] = value[0];
    }
    out.push_back(std::move(effect));
  }
  return out;
}

// The audio half of _syncMedia and the bus updates of LiveEngine.render():
// every voice of a clip with sound, at its transport time and rate, with
// clip volume x layer volume x A/V x weight x crossfader, silent when its layer
// is hidden; layer pan and group buses; master volume and pan.
void Compositor::updateAudio(const json::Value& voicesJson, const std::map<std::string, const json::Value*>& layerById,
                             const std::function<const json::Value*(const json::Value&)>& groupOf, const std::function<bool(const json::Value&)>& visible) {
  if (!mixer_) return;
  const json::Value& project = project_;
  const double crossfader = clamp01(get(project, "crossfader"), 0.5);
  const std::string curve = string(project, "crossfaderCurve", "overlap");
  audio::MixUpdate update;
  update.bpm = number(get(project, "bpm"), 120);
  update.wait = !asyncCompile_;  // test rendering has reverbs ready at once
  if (voicesJson.isArray())
    for (const auto& item : voicesJson.asArray()) {
      const auto layerFound = layerById.find(string(item, "layerId"));
      const auto clipFound = clips_.find(string(item, "clipId"));
      if (layerFound == layerById.end() || clipFound == clips_.end()) continue;
      const json::Value& layer = *layerFound->second;
      const json::Value& clip = *clipFound->second;
      const std::string kind = string(clip, "kind");
      const json::Value* pair = get(clip, "audio");
      std::string path = pair && pair->isObject() ? string(*pair, "path") : "";
      if (path.empty() && (kind == "video" || kind == "audio") && number(get(clip, "sequenceFps")) <= 0) path = string(clip, "path");
      if (path.empty()) continue;
      const audio::AudioTrack* track = audioTrack(path);
      if (!track) continue;
      const double fader = crossfadeGain(busOf(get(layer, "group")), crossfader, curve);
      const double gain = visible(layer) && !isFalse(get(clip, "useAudio"))
                              ? number(get(clip, "volume"), 1) * number(get(layer, "volume"), 1) * clamp01(get(layer, "av"), 1) * number(get(item, "weight"), 1) * fader
                              : 0;
      audio::VoiceUpdate voice;
      voice.key = string(item, "voiceId").empty() ? string(item, "clipId") : string(item, "voiceId");
      voice.clipId = string(item, "clipId");
      voice.track = audio_[path].track;
      const json::Value* time = get(item, "time");
      voice.time = time && time->isNumber() ? time->asNumber() : number(get(item, "position")) * number(get(clip, "duration"), track->duration());
      const bool playing = !isFalse(get(item, "playing"));
      voice.rate = playing ? number(get(item, "rate"), 1) * number(get(item, "direction"), 1) : 0;
      voice.gain = gain;
      voice.pan = std::clamp(number(get(clip, "pan")), -1.0, 1.0);
      voice.layerId = string(layer, "id");
      voice.effects = audioEffectUpdates(catalog_, get(clip, "audioEffects"));
      update.voices.push_back(std::move(voice));
    }
  for (const auto& [id, layer] : layerById) {
    audio::BusUpdate bus;
    bus.pan = std::clamp(number(get(*layer, "pan")), -1.0, 1.0);
    if (const json::Value* group = groupOf(*layer)) bus.groupId = string(*group, "id");
    bus.effects = audioEffectUpdates(catalog_, get(*layer, "audioEffects"));
    update.layers[id] = bus;
  }
  if (const json::Value* groups = get(project, "groups"); groups && groups->isArray())
    for (const auto& group : groups->asArray()) {
      audio::BusUpdate bus;
      bus.gain = truthy(get(group, "bypass")) ? 0 : clamp01(get(group, "volume"), 1) * crossfadeGain(busOf(get(group, "crossfader")), crossfader, curve);
      bus.pan = std::clamp(number(get(group, "pan")), -1.0, 1.0);
      bus.effects = audioEffectUpdates(catalog_, get(group, "audioEffects"));
      update.groups[string(group, "id")] = bus;
    }
  update.master.gain = std::clamp(number(get(project, "masterVolume"), 1), 0.0, 4.0) * clamp01(get(project, "av"), 1);
  update.master.effects = audioEffectUpdates(catalog_, get(project, "audioEffects"));
  update.master.pan = std::clamp(number(get(project, "pan")), -1.0, 1.0);
  mixer_->update(update);
}

void Compositor::render(const json::Value& voicesJson, double now, double beat, const json::Value* params) {
  if (!loaded()) throw std::runtime_error("No project is loaded.");
  // Animated values for this frame, on a copy that shares everything else.
  if (params && params->isObject() && !params->asObject().empty()) {
    json::Value frame = loaded_;
    for (const auto& [path, value] : params->asObject()) {
      json::Value next;
      if (json::withPath(frame, path, value, next)) frame = std::move(next);
      else report("param-path:" + path);
    }
    project_ = std::move(frame);
    index();
  } else if (!project_.isObject() || project_.data.index() != loaded_.data.index() || std::get<std::shared_ptr<json::Object>>(project_.data) != std::get<std::shared_ptr<json::Object>>(loaded_.data)) {
    project_ = loaded_;
    index();
  }
  // Two at a time: a project may name many.
  for (std::size_t at = 0; at < std::min<std::size_t>(2, coming_.size());) {
    image(coming_[at].first, coming_[at].second);
    if (opening("i" + coming_[at].first + "\n" + coming_[at].second)) ++at;
    else coming_.erase(coming_.begin() + static_cast<std::ptrdiff_t>(at));
  }
  ++frameIndex_;
  forgetOpenings();
  std::erase_if(lives_, [this](const auto& item) { return item.second.used + 180 < frameIndex_; });
  now_ = now;
  isf_->beginFrame();
  isf_->setAudio(audioWave_, audioFft_);
  const json::Value& project = project_;
  beat_ = beat >= 0 ? beat : now * number(get(project, "bpm"), 120) / 60;
  const auto width = static_cast<std::uint32_t>(std::clamp(number(get(project, "width"), 1280), 16.0, 8192.0));
  const auto height = static_cast<std::uint32_t>(std::clamp(number(get(project, "height"), 720), 16.0, 8192.0));
  ensureTargets(width, height);

  std::map<std::string, const json::Value*> groups;
  if (const json::Value* list = get(project, "groups"); list && list->isArray()) {
    for (const auto& group : list->asArray()) groups[string(group, "id")] = &group;
  }
  auto groupOf = [&](const json::Value& layer) -> const json::Value* {
    const std::string id = string(layer, "groupId");
    if (id.empty()) return nullptr;
    const auto found = groups.find(id);
    return found != groups.end() ? found->second : nullptr;
  };
  const auto& layers = project.find("layers")->asArray();
  bool hasSolo = std::any_of(layers.begin(), layers.end(), [](const json::Value& layer) { return truthy(get(layer, "solo")); });
  for (const auto& [id, group] : groups) hasSolo = hasSolo || truthy(get(*group, "solo"));
  auto visible = [&](const json::Value& layer) {
    const json::Value* group = groupOf(layer);
    return !truthy(get(project, "bypass")) && !truthy(get(layer, "bypass")) && !(group && truthy(get(*group, "bypass"))) &&
           (!hasSolo || truthy(get(layer, "solo")) || (group && truthy(get(*group, "solo"))));
  };

  hasSolo_ = hasSolo;
  visible_ = visible;
  std::map<std::string, const json::Value*> layerById;
  for (const auto& layer : layers) layerById[string(layer, "id")] = &layer;
  std::map<std::string, std::vector<Voice>> byLayer;
  if (voicesJson.isArray()) {
    for (const auto& item : voicesJson.asArray()) {
      Voice voice;
      const auto layerFound = layerById.find(string(item, "layerId"));
      voice.clipId = string(item, "clipId");
      const auto clipFound = clips_.find(voice.clipId);
      if (layerFound == layerById.end() || clipFound == clips_.end()) continue;
      voice.layer = layerFound->second;
      voice.clip = clipFound->second;
      voice.voiceId = string(item, "voiceId");
      if (const json::Value* time = get(item, "time"); time && time->isNumber()) { voice.time = time->asNumber(); voice.hasTime = true; }
      voice.position = number(get(item, "position"));
      voice.weight = number(get(item, "weight"), 1);
      if (const json::Value* rate = get(item, "rate"); rate && rate->isNumber()) { voice.hasRate = true; voice.rate = rate->asNumber(); }
      voice.direction = number(get(item, "direction"), 1);
      voice.playing = !isFalse(get(item, "playing"));
      if (const json::Value* progress = get(item, "transitionProgress"); progress && progress->isNumber()) {
        voice.transitioning = true;
        voice.transitionProgress = progress->asNumber();
      }
      voice.incoming = truthy(get(item, "transitionIncoming"));
      voice.transitionMode = string(item, "transitionMode");
      const std::string kind = string(*voice.clip, "kind");
      if (visible(*voice.layer) && kind != "audio" && !isFalse(get(*voice.clip, "useVideo"))) byLayer[string(*voice.layer, "id")].push_back(std::move(voice));
    }
  }

  updateAudio(voicesJson, layerById, groupOf, visible);
  // Routers reading a specific layer or group need a cached copy of it.
  cached_.clear();
  for (const auto& [layerId, list] : byLayer) {
    (void)layerId;
    for (const Voice& voice : list) {
      const SourceDefinition* definition = string(*voice.clip, "kind") == "source" ? catalog_.source(string(*voice.clip, "source")) : nullptr;
      const json::Value* params = get(*voice.clip, "params");
      const std::string input = params ? string(*params, "input") : "";
      if (definition && definition->kind == "router" && !input.empty() && input != "below") {
        std::string id = input;
        for (const char* prefix : {"layer:", "group:"}) if (id.rfind(prefix, 0) == 0) id = id.substr(std::string(prefix).size());
        cached_.insert(id);
      }
    }
  }
  gpu::Texture* composition = targets_[3].get();
  device_.clear(*composition);
  std::vector<Unit> units;
  for (std::size_t index = 0; index < layers.size();) {
    const json::Value* group = groupOf(layers[index]);
    if (!group) { units.push_back({nullptr, {&layers[index]}, busOf(get(layers[index], "group"))}); ++index; continue; }
    Unit unit{group, {}, busOf(get(*group, "crossfader"))};
    const std::string id = string(*group, "id");
    while (index < layers.size() && string(layers[index], "groupId") == id) unit.layers.push_back(&layers[index++]);
    units.push_back(std::move(unit));
  }
  const Pair pair{targets_[3].get(), targets_[4].get()};
  bool busesDone = false;
  for (const Unit& unit : units) {
    if (!unit.bus) { composition = renderUnit(unit, composition, pair, byLayer, now); continue; }
    if (busesDone) continue;
    busesDone = true;
    std::vector<Unit> bused;
    std::copy_if(units.begin(), units.end(), std::back_inserter(bused), [](const Unit& item) { return item.bus != 0; });
    if (gpu::Texture* mixed = renderBuses(bused, now, byLayer)) {
      gpu::Texture* next = composition == pair.first ? pair.second : pair.first;
      composite(*composition, *mixed, *next, "normal", 1, now);
      composition = next;
    }
  }
  routerBase_ = nullptr;
  composition = process(composition, project, "composition");
  finished_ = composition;
  const bool dark = truthy(get(project, "blackout")) || truthy(get(project, "bypass"));
  copy(*composition, *output_, dark ? 0 : clamp01(get(project, "masterOpacity"), 1) * clamp01(get(project, "av"), 1), true);
  for (auto it = clocks_.begin(); it != clocks_.end();) it = frameIndex_ - it->second.used > 300 ? clocks_.erase(it) : std::next(it);
  for (auto it = cacheUsed_.begin(); it != cacheUsed_.end();) {
    // _pruneTargets(): layer caches and feedback buffers go after ~2 s (120 frames) unused.
    if (frameIndex_ - it->second > 120) { cache_.erase(it->first); it = cacheUsed_.erase(it); } else ++it;
  }
  // _pruneCanvasSources(): canvas sources go after 300 frames unused.
  for (auto it = canvasSources_.begin(); it != canvasSources_.end();) it = frameIndex_ - it->second.used > 300 ? canvasSources_.erase(it) : std::next(it);
  for (auto it = feedbackUsed_.begin(); it != feedbackUsed_.end();) {
    if (frameIndex_ - it->second > 120) { feedback_.erase(it->first); it = feedbackUsed_.erase(it); } else ++it;
  }
  visible_ = nullptr;
}

}  // namespace prism::core
