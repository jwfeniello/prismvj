#include "core/isf.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <chrono>
#include <vector>

#include "media/image_decoder.h"

namespace prism::core {

namespace {
const char* const kUnpremultiply = R"(#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
void main() { vec4 c = texture(uImage, uv); frag = c.a > 0.00001 ? vec4(c.rgb / c.a, c.a) : vec4(0.0); })";
const char* const kPremultiply = R"(#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
void main() { vec4 c = clamp(texture(uImage, uv), 0.0, 1.0); frag = vec4(c.rgb * c.a, c.a); })";
constexpr std::uint32_t kMaxSize = 8192;

const json::Value* get(const json::Value& object, const char* key) { return object.isObject() ? object.find(key) : nullptr; }
std::string text(const json::Value& object, const char* key) {
  const json::Value* value = get(object, key);
  return value && value->isString() ? value->asString() : std::string();
}
bool finite(const json::Value* value) { return value && value->isNumber() && std::isfinite(value->asNumber()); }
bool truthy(const json::Value* value) {
  if (!value || value->isNull()) return false;
  if (value->isBool()) return value->asBool();
  if (value->isNumber()) return value->asNumber() != 0;
  if (value->isString()) return !value->asString().empty();
  return true;
}
// Number(value) for long choices: numbers, booleans and numeric strings.
double toNumber(const json::Value* value) {
  if (!value || value->isNull()) return 0;
  if (value->isNumber()) return value->asNumber();
  if (value->isBool()) return value->asBool() ? 1 : 0;
  if (value->isString()) { try { return std::stod(value->asString()); } catch (...) { return 0; } }
  return 0;
}
std::vector<double> hexColor(const json::Value* value) {
  std::string hex = "ffffffff";
  if (value && value->isString()) {
    const std::string& s = value->asString();
    const bool ok = (s.size() == 7 || s.size() == 9) && s[0] == '#' && std::all_of(s.begin() + 1, s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
    if (ok) hex = s.substr(1);
  }
  std::vector<double> rgba;
  for (std::size_t i = 0; i < 8; i += 2) rgba.push_back(i < hex.size() ? std::stoi(hex.substr(i, 2), nullptr, 16) / 255.0 : 1.0);
  return rgba;
}
// evaluateSize() from reference/fx/isf.js: the parsed pass-size expression tree.
double evaluateSize(const json::Value* node, const std::map<std::string, double>& values, int depth = 0) {
  if (!node || !node->isObject() || depth > 64) return 0;
  if (const json::Value* n = node->find("n")) return n->isNumber() ? n->asNumber() : 0;
  if (const json::Value* v = node->find("v")) {
    const auto found = v->isString() ? values.find(v->asString()) : values.end();
    return found != values.end() && std::isfinite(found->second) ? found->second : 0;
  }
  if (const json::Value* f = node->find("f"); f && f->isString()) {
    std::vector<double> args;
    if (const json::Value* list = node->find("args"); list && list->isArray()) for (const auto& arg : list->asArray()) args.push_back(evaluateSize(&arg, values, depth + 1));
    const std::string& name = f->asString();
    auto arg = [&](std::size_t i) { return i < args.size() ? args[i] : std::nan(""); };
    if (name == "clamp") return std::min(std::max(arg(0), arg(1)), arg(2));
    if (name == "floor") return std::floor(arg(0));
    if (name == "ceil") return std::ceil(arg(0));
    if (name == "round") return std::floor(arg(0) + 0.5);  // Math.round
    if (name == "abs") return std::abs(arg(0));
    if (name == "sqrt") return std::sqrt(arg(0));
    if (name == "sin") return std::sin(arg(0));
    if (name == "cos") return std::cos(arg(0));
    if (name == "max") return std::max(arg(0), arg(1));
    if (name == "min") return std::min(arg(0), arg(1));
    if (name == "pow") return std::pow(arg(0), arg(1));
    return 0;
  }
  const double a = evaluateSize(node->find("a"), values, depth + 1);
  const std::string op = text(*node, "op");
  if (op == "neg") return -a;
  if (op == "?") return evaluateSize(node->find("c"), values, depth + 1) != 0 ? a : evaluateSize(node->find("b"), values, depth + 1);
  const double b = evaluateSize(node->find("b"), values, depth + 1);
  if (op == "+") return a + b;
  if (op == "-") return a - b;
  if (op == "*") return a * b;
  if (op == "/") return b != 0 ? a / b : 0;
  if (op == "%") return b != 0 ? std::fmod(a, b) : 0;
  if (op == "<") return a < b;
  if (op == ">") return a > b;
  if (op == "<=") return a <= b;
  if (op == ">=") return a >= b;
  if (op == "==") return a == b;
  if (op == "!=") return a != b;
  if (op == "&&") return a != 0 ? b : a;
  if (op == "||") return a != 0 ? a : b;
  return 0;
}
}  // namespace

void IsfRuntime::setAudio(std::vector<std::uint8_t> wave, std::vector<std::uint8_t> fft) {
  wave_ = std::move(wave);
  fft_ = std::move(fft);
}

IsfRuntime::IsfRuntime(gpu::Device& device, std::function<void(const std::string&)> report) : device_(device), report_(std::move(report)) {
  unpremultiply_ = device_.createProgram(gpu::kFullscreenVertexShader, kUnpremultiply);
  premultiply_ = device_.createProgram(gpu::kFullscreenVertexShader, kPremultiply);
}

IsfRuntime::~IsfRuntime() = default;

gpu::Texture& IsfRuntime::sized(Instance& instance, const std::string& key, std::uint32_t width, std::uint32_t height) {
  auto& slot = instance.copies[key];
  if (!slot || slot->width() != width || slot->height() != height) slot = device_.createTexture(width, height);
  return *slot;
}

const gpu::Texture* IsfRuntime::straight(Instance& instance, const char* key, const gpu::Texture* input, std::uint32_t width, std::uint32_t height) {
  if (!input) return nullptr;
  gpu::Texture& target = sized(instance, key, width, height);
  device_.draw(*unpremultiply_, target, {}, {{"uImage", input}});
  return &target;
}

// _audioTexture(): the waveform or spectrum resampled to `count` texels,
// rebuilt once per frame. Without data waveforms sit at 0.5, spectra at 0.
const gpu::Texture* IsfRuntime::audioTexture(const std::string& role, std::uint32_t count) {
  count = std::clamp<std::uint32_t>(count, 1, 4096);
  const std::string key = role + ":" + std::to_string(count);
  auto& slot = audio_[key];
  if (slot.texture && slot.frame == frame_) return slot.texture.get();
  const std::vector<std::uint8_t>& source = role == "wave" ? wave_ : fft_;
  std::vector<std::uint8_t> data(static_cast<std::size_t>(count) * 4);
  for (std::uint32_t i = 0; i < count; ++i) {
    double value = role == "wave" ? 128 : 0;
    if (!source.empty()) {
      const double position = static_cast<double>(i) / std::max<std::uint32_t>(1, count - 1) * static_cast<double>(source.size() - 1);
      const std::size_t low = static_cast<std::size_t>(std::floor(position)), high = std::min(source.size() - 1, low + 1);
      value = source[low] + (static_cast<double>(source[high]) - source[low]) * (position - static_cast<double>(low));
    }
    // Uint8Array stores truncate toward zero.
    data[i * 4] = data[i * 4 + 1] = data[i * 4 + 2] = static_cast<std::uint8_t>(std::clamp(value, 0.0, 255.0));
    data[i * 4 + 3] = 255;
  }
  slot.texture = device_.createTexture(count, 1, data.data());
  slot.frame = frame_;
  return slot.texture.get();
}

const gpu::Texture* IsfRuntime::asset(const std::string& url) {
  if (url.empty() || badAssets_.count(url)) return nullptr;
  auto& slot = assets_[url];
  if (slot) return slot.get();
  try {
    const media::Image image = media::decodeDataUrl(url);
    const std::size_t row = static_cast<std::size_t>(image.width) * 4;
    std::vector<std::uint8_t> flipped(image.rgba.size());
    for (std::uint32_t y = 0; y < image.height; ++y) std::copy_n(image.rgba.data() + row * (image.height - 1 - y), row, flipped.data() + row * y);
    slot = device_.createTexture(image.width, image.height, flipped.data());
  } catch (const std::exception& problem) {
    assets_.erase(url);
    badAssets_[url] = true;
    report_(std::string("isf-image: ") + problem.what());
    return nullptr;
  }
  return slot.get();
}

void IsfRuntime::beginFrame() {
  ++frame_;
  if (frame_ % 60) return;
  for (auto it = instances_.begin(); it != instances_.end();) it = frame_ - it->second.used > 120 ? instances_.erase(it) : std::next(it);
}

const gpu::Texture* IsfRuntime::run(const std::string& key, const json::Value& entry, const IsfSources& sources, const json::Value* paramsIn,
                                    double progress, double time, std::uint32_t width, std::uint32_t height) {
  const json::Value* isf = get(entry, "isf");
  const std::string id = text(entry, "id");
  if (!isf) return nullptr;
  const json::Value* program = get(*isf, "program");
  if (!program) return nullptr;
  const std::string vertex = text(*program, "vertex"), fragment = text(*program, "fragment");
  const std::string programKey = id + '\0' + vertex + '\0' + fragment;
  if (failed_.count(programKey)) return nullptr;
  auto& compiled = programs_[programKey];
  if (!compiled) {
    try {
      compiled = device_.createProgram(vertex, fragment);
    } catch (const std::exception& problem) {
      failed_[programKey] = true;
      programs_.erase(programKey);
      report_("compile:isf:" + id + ": " + std::string(problem.what()).substr(0, 600));
      return nullptr;
    }
  }
  gpu::Program& shader = *compiled;

  Instance& instance = instances_[key];
  if (instance.definitionId != programKey) { instance = Instance{}; instance.definitionId = programKey; }
  instance.used = frame_;

  // Declared defaults, then the stored values (_defaults).
  json::Object params;
  if (const json::Value* list = get(entry, "params"); list && list->isArray()) {
    for (const auto& param : list->asArray()) if (const json::Value* fallback = get(param, "default")) params[text(param, "key")] = *fallback;
  }
  if (paramsIn && paramsIn->isObject()) for (const auto& [name, value] : paramsIn->asObject()) params[name] = value;
  auto param = [&](const std::string& name) -> const json::Value* {
    const auto found = params.find(name);
    return found != params.end() ? &found->second : nullptr;
  };

  width = std::clamp<std::uint32_t>(width, 1, kMaxSize);
  height = std::clamp<std::uint32_t>(height, 1, kMaxSize);
  const json::Value* images = get(*isf, "images");
  bool usesBelow = false;
  if (images && images->isArray()) for (const auto& image : images->asArray()) usesBelow = usesBelow || text(image, "role") == "param";
  const gpu::Texture* input = straight(instance, "input", sources.input, width, height);
  const gpu::Texture* start = straight(instance, "start", sources.start, width, height);
  const gpu::Texture* end = straight(instance, "end", sources.end, width, height);
  const gpu::Texture* below = usesBelow ? straight(instance, "below", sources.below, width, height) : nullptr;

  const double delta = instance.hasLastTime ? std::clamp(time - instance.lastTime, 0.0, 1.0) : 1.0 / 60;
  instance.hasLastTime = true;
  instance.lastTime = time;
  // DATE: year, month, day, seconds into the day (local time).
  const auto clock = std::chrono::system_clock::now();
  const std::time_t seconds = std::chrono::system_clock::to_time_t(clock);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &seconds);
#else
  localtime_r(&seconds, &local);
#endif
  const double millis = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(clock.time_since_epoch()).count() % 1000);
  const std::vector<double> date{static_cast<double>(local.tm_year + 1900), static_cast<double>(local.tm_mon + 1), static_cast<double>(local.tm_mday),
                                 local.tm_hour * 3600.0 + local.tm_min * 60.0 + local.tm_sec + millis / 1000};

  const json::Value* passes = get(*isf, "passes");
  const json::Value* uniforms = get(*isf, "uniforms");
  // assets maps image names or paths to data: URLs.
  const json::Value* assets = get(*isf, "assets");
  auto assetUrl = [&](const std::string& first, const std::string& second) {
    for (const std::string& key : {first, second}) {
      if (key.empty() || !assets || !assets->isObject()) continue;
      if (const json::Value* url = assets->find(key); url && url->isString()) return url->asString();
    }
    return std::string();
  };
  // _sizeValues(): WIDTH, HEIGHT and every input by key, for pass sizes.
  std::map<std::string, double> sizeValues{{"WIDTH", width}, {"HEIGHT", height}};
  if (uniforms && uniforms->isArray()) {
    for (const auto& uniform : uniforms->asArray()) {
      const std::string key = text(uniform, "key");
      if (key.empty()) continue;
      const json::Value* value = param(key);
      if (text(uniform, "type") == "long") {
        const json::Value* choices = get(uniform, "values");
        const auto& list = choices && choices->isArray() ? choices->asArray() : json::Array{};
        if (list.empty()) { sizeValues[key] = 0; continue; }
        const auto at = static_cast<std::size_t>(std::clamp(std::trunc(toNumber(value)), 0.0, static_cast<double>(list.size() - 1)));
        sizeValues[key] = list[at].isNumber() ? list[at].asNumber() : 0;
      } else if (value && value->isBool()) sizeValues[key] = value->asBool() ? 1 : 0;
      else sizeValues[key] = finite(value) ? value->asNumber() : 0;
    }
  }
  if (!passes || !passes->isArray() || passes->asArray().empty()) return nullptr;
  const gpu::Texture* result = nullptr;
  std::size_t index = 0;
  for (const auto& pass : passes->asArray()) {
    const std::string target = text(pass, "target");
    // FLOAT buffers are half-float targets, as WebGL draws them with EXT_color_buffer_float.
    const bool wide = truthy(get(pass, "float")) && !target.empty();
    // _passSize(): WIDTH/HEIGHT expressions, rounded like Math.round.
    auto size = [&](const char* key, std::uint32_t fallback) {
      const json::Value* node = get(pass, key);
      if (!node || node->isNull()) return fallback;
      const double value = std::floor(evaluateSize(node, sizeValues) + 0.5);
      return std::isfinite(value) && value >= 1 ? static_cast<std::uint32_t>(std::min<double>(kMaxSize, value)) : fallback;
    };
    const std::uint32_t w = size("width", width), h = size("height", height);
    gpu::Texture* dest = nullptr;
    Buffer* buffer = nullptr;
    if (!target.empty()) {
      buffer = &instance.buffers[target];
      if (!buffer->front || buffer->front->width() != w || buffer->front->height() != h || buffer->wide != wide) {
        const gpu::Format format = wide ? gpu::Format::RGBA16F : gpu::Format::RGBA8;
        buffer->front = device_.createTexture(w, h, nullptr, format);
        buffer->back = device_.createTexture(w, h, nullptr, format);
        buffer->wide = wide;
      }
      dest = buffer->back.get();
    } else {
      dest = &sized(instance, "pass" + std::to_string(index), w, h);
    }
    // Persistent buffers keep what was there; everything else starts clear.
    if (!truthy(get(pass, "persistent"))) device_.clear(*dest);

    gpu::UniformValues values{{"PASSINDEX", {static_cast<double>(index)}}, {"RENDERSIZE", {static_cast<double>(w), static_cast<double>(h)}},
                              {"TIME", {time}}, {"TIMEDELTA", {delta}}, {"DATE", date}, {"FRAMEINDEX", {static_cast<double>(instance.frame)}}};
    if (uniforms && uniforms->isArray()) {
      for (const auto& uniform : uniforms->asArray()) {
        const std::string name = text(uniform, "glsl"), type = text(uniform, "type");
        if (name.empty()) continue;
        if (text(uniform, "role") == "progress") { values[name] = {std::clamp(std::isfinite(progress) ? progress : 0.0, 0.0, 1.0)}; continue; }
        const json::Value* value = param(text(uniform, "key"));
        if (type == "float") values[name] = {finite(value) ? value->asNumber() : 0.0};
        else if (type == "bool") values[name] = {truthy(value) ? 1.0 : 0.0};
        else if (type == "long") {
          const json::Value* choices = get(uniform, "values");
          const auto& list = choices && choices->isArray() ? choices->asArray() : json::Array{};
          if (list.empty()) { values[name] = {0}; continue; }
          const auto at = static_cast<std::size_t>(std::clamp(std::trunc(toNumber(value)), 0.0, static_cast<double>(list.size() - 1)));
          values[name] = {list[at].isNumber() ? list[at].asNumber() : 0.0};
        } else if (type == "color") values[name] = hexColor(value);
        else if (type == "point") {
          double x = 0.5, y = 0.5;
          if (value && value->isArray() && value->asArray().size() >= 2 && finite(&value->asArray()[0]) && finite(&value->asArray()[1])) {
            x = value->asArray()[0].asNumber();
            y = value->asArray()[1].asNumber();
          }
          if (text(uniform, "mode") == "pixels") values[name] = {x * w, y * h};
          else values[name] = {x, y};
        }
      }
    }
    gpu::TextureBindings textures;
    if (images && images->isArray()) {
      for (const auto& image : images->asArray()) {
        const std::string name = text(image, "glsl"), role = text(image, "role");
        const gpu::Texture* texture = nullptr;
        if (role == "input") texture = input;
        else if (role == "start") texture = start;
        else if (role == "end") texture = end;
        else if (role == "wave" || role == "fft") texture = audioTexture(role, static_cast<std::uint32_t>(toNumber(get(image, "count"))));
        else if (role == "buffer") {
          const auto found = instance.buffers.find(text(image, "name"));
          texture = found != instance.buffers.end() ? found->second.front.get() : nullptr;
        } else if (role == "imported") {
          texture = asset(assetUrl(text(image, "path"), text(image, "name")));
        } else {
          // Image params: None, This input, Below this layer, Bundled image.
          const json::Value* choice = param(text(image, "key"));
          const double picked = choice && !choice->isNull() ? std::trunc(toNumber(choice)) : 1;
          if (picked == 1) texture = input;
          else if (picked == 2) texture = below;
          else if (picked == 3) texture = asset(assetUrl(text(image, "name"), ""));
        }
        textures[name] = texture;  // null binds the device's transparent texture
        values["_" + name + "_imgSize"] = {static_cast<double>(texture ? texture->width() : w), static_cast<double>(texture ? texture->height() : h)};
      }
    }
    device_.draw(shader, *dest, values, textures);
    if (buffer) { std::swap(buffer->front, buffer->back); result = buffer->front.get(); }
    else result = dest;
    ++index;
  }
  ++instance.frame;
  gpu::Texture& output = sized(instance, "output", width, height);
  device_.draw(*premultiply_, output, {}, {{"uImage", result}});
  return &output;
}

}  // namespace prism::core
