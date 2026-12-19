#include "logic/animation.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "logic/model.h"

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr double kPi = 3.14159265358979323846;
const Value* get(const Value* v, const char* key) { return v && v->isObject() ? v->find(key) : nullptr; }
double num(const Value* v) { return v && v->isNumber() ? v->asNumber() : NAN; }
double num(const Value* v, const char* key) { return num(get(v, key)); }
bool finite(double v) { return std::isfinite(v); }
double clamp(double value, double min = 0, double max = 1) { return std::min(max, std::max(min, value)); }
double fract(double value) { return value - std::floor(value); }
bool truthy(const Value* v) {
  if (!v || v->isNull()) return false;
  if (v->isBool()) return v->asBool();
  if (v->isNumber()) return v->asNumber() != 0 && !std::isnan(v->asNumber());
  if (v->isString()) return !v->asString().empty();
  return true;
}
std::string str(const Value* v, const char* key) { const Value* f = get(v, key); return f && f->isString() ? f->asString() : ""; }
double jsRound(double value) { return std::floor(value + 0.5); }

// hash(step, seed): Math.imul(step | 0, ...) and the murmur finalizer.
double hash(double step, std::uint32_t seed) {
  const auto s = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int64_t>(std::trunc(step))));
  std::uint32_t value = (s * 0x9e3779b1u) ^ seed;
  value = (value ^ (value >> 16)) * 0x85ebca6bu;
  value = (value ^ (value >> 13)) * 0xc2b2ae35u;
  return static_cast<double>(value ^ (value >> 16)) / 4294967296.0;
}

const std::map<std::string, std::vector<std::tuple<std::string, double, double>>>& dashboardTable() {
  static const std::map<std::string, std::vector<std::tuple<std::string, double, double>>> table{
      {"clip", {{"opacity", 0, 1}, {"volume", 0, 4}, {"speed", 0, 4}, {"scale", 0, 10}, {"rotation", -180, 180}, {"pan", -1, 1}, {"x", -1, 1}, {"y", -1, 1}}},
      {"layer", {{"opacity", 0, 1}, {"volume", 0, 1}, {"transition", 0, 10}, {"scale", 0, 10}, {"rotation", -180, 180}, {"pan", -1, 1}, {"x", -1, 1}, {"y", -1, 1}}},
      {"group", {{"opacity", 0, 1}, {"volume", 0, 1}, {"speed", 0, 4}, {"scale", 0, 10}, {"rotation", -180, 180}, {"pan", -1, 1}, {"x", -1, 1}, {"y", -1, 1}}},
      {"composition", {{"masterOpacity", 0, 1}, {"masterVolume", 0, 4}, {"crossfader", 0, 1}, {"speed", 0, 4}, {"scale", 0, 10}, {"rotation", -180, 180}, {"pan", -1, 1}, {"bpm", 20, 300}}},
  };
  return table;
}
std::optional<std::pair<double, double>> dashboardParameter(const std::string& scope, const Value* key) {
  const auto table = dashboardTable().find(scope);
  if (table == dashboardTable().end() || !key || !key->isString()) return std::nullopt;
  for (const auto& [name, min, max] : table->second) if (name == key->asString()) return std::pair{min, max};
  return std::nullopt;
}
}  // namespace

Folded foldPhase(const Value& animation, double travel) {
  const double lo = std::min(num(&animation, "inPoint"), num(&animation, "outPoint") - 0.001), hi = std::max(num(&animation, "outPoint"), lo + 0.001), span = hi - lo;
  const double cycle = std::floor(travel);
  const std::string loop = str(&animation, "loop");
  if (loop == "once") return {lo + span * clamp(travel), 0};
  if (loop == "pingpong") {
    const double t = fract(travel / 2) * 2;
    return {lo + span * (t <= 1 ? t : 2 - t), std::floor(travel / 2)};
  }
  if (loop == "random") return {lo + span * hash(cycle, 0x2545f491u), cycle};
  return {lo + span * fract(travel), cycle};
}

double shapeValue(const Value& animation, double phase, double cycle) {
  const double p = clamp(phase);
  const std::string shape = str(&animation, "shape");
  if (shape == "sine") return 0.5 - 0.5 * std::cos(p * kPi * 2);
  if (shape == "triangle") return 1 - std::abs(p * 2 - 1);
  if (shape == "square") return p < 0.5 ? 0 : 1;
  if (shape == "random") return hash(cycle * 64 + std::floor(p * 16), 0x51ed27u);
  if (shape == "envelope") {
    const Value* points = get(&animation, "points");
    if (!points || !points->isArray() || points->asArray().empty()) return p;
    const Array& list = points->asArray();
    auto x = [&](std::size_t i) { return num(&list[i].asArray()[0]); };
    auto y = [&](std::size_t i) { return num(&list[i].asArray()[1]); };
    if (p <= x(0)) return y(0);
    for (std::size_t i = 1; i < list.size(); ++i) {
      if (p <= x(i)) {
        return truthy(get(&animation, "stepped")) || x(i) - x(i - 1) < 1e-9 ? y(i - 1) : y(i - 1) + (y(i) - y(i - 1)) * (p - x(i - 1)) / (x(i) - x(i - 1));
      }
    }
    return y(list.size() - 1);
  }
  return p;
}

Value outputValue(const Value& animation, double normalized) {
  const double value = clamp(truthy(get(&animation, "invert")) ? 1 - normalized : normalized);
  const std::string type = str(&animation, "valueType");
  if (type == "bool") return value >= 0.5;
  if (type == "choice") return std::min(num(&animation, "count") - 1, std::floor(value * num(&animation, "count")));
  const double min = num(&animation, "min"), max = num(&animation, "max");
  const double result = min + (max - min) * value;
  return type == "int" ? jsRound(result) : result;
}

double bandLevel(const std::vector<double>* spectrum, double lo, double hi) {
  if (!spectrum || spectrum->empty()) return 0;
  const double n = static_cast<double>(spectrum->size());
  const double start = std::min(n - 1, std::floor(std::min(lo, hi) * n));
  const double end = std::max(start + 1, std::ceil(std::max(lo, hi) * n));
  double sum = 0;
  for (double i = start; i < end && i < n; ++i) sum += (*spectrum)[static_cast<std::size_t>(i)];
  return sum / std::max(1.0, std::min(end, n) - start);
}

Value createAnimation(const Value* mode, const Value* param) {
  const std::vector<std::string> types{"float", "int", "bool", "choice"};
  const Value* typeValue = get(param, "type");
  const std::string type = typeValue && typeValue->isString() && std::find(types.begin(), types.end(), typeValue->asString()) != types.end() ? typeValue->asString() : "float";
  const double min = finite(num(param, "min")) ? num(param, "min") : 0, max = finite(num(param, "max")) ? num(param, "max") : 1;
  Object input{{"mode", mode && !mode->isNull() ? *mode : Value("timeline")}, {"valueType", type}, {"min", min}, {"max", max}};
  if (const Value* options = get(param, "options"); options && options->isArray()) input["count"] = static_cast<double>(options->asArray().size());
  return normalizeAnimation(input, param && param->isObject() ? *param : Value(Object{}));
}

bool writeOwner(const std::string& scope, Value& owner, const std::string& key, const Value& value) {
  Object* o = json::mutableObject(owner);
  if (!o) return false;
  if ((scope == "effect" || scope == "audiofx") && key != "opacity" && key != "enabled") {
    Value& params = (*o)["params"];
    if (!params.isObject()) params = Object{};
    (*json::mutableObject(params))[key] = value;
    return true;
  }
  if (scope == "clip" && key.rfind("source.", 0) == 0) {
    Value& params = (*o)["params"];
    if (!params.isObject()) params = Object{};
    (*json::mutableObject(params))[key.substr(7)] = value;
    if (key == "source.color" && value.isString()) (*o)["color"] = value.asString().substr(0, 7);
    return true;
  }
  (*o)[key] = value;
  return true;
}

Value Animator::evaluate(int id, const Value& animation, const Context& context) {
  auto [it, created] = states_.try_emplace(id);
  State& state = it->second;
  if (created) state.travel = truthy(get(&animation, "phase")) ? num(&animation, "phase") : 0;
  const double dt = clamp(finite(context.dt) ? context.dt : 0, 0, 1);
  const double direction = num(&animation, "direction"), rate = num(&animation, "speed") * direction;
  const std::string mode = str(&animation, "mode");
  const Value* fft = get(&animation, "fft");
  double normalized;
  if (mode == "dashboard") {
    normalized = clamp(context.dial.isNull() ? 0 : num(&context.dial));
    state.phase = normalized;
  } else if (mode == "clip") {
    state.phase = clamp(context.clipPosition && finite(*context.clipPosition) ? *context.clipPosition : 0);
    normalized = shapeValue(animation, *state.phase, 0);
  } else if (mode == "fft") {
    const double level = clamp(bandLevel(context.spectrum, num(fft, "lo"), num(fft, "hi")) * num(fft, "gain"));
    // Fall: 0 = instant release, 1 = slowest decay, framerate independent.
    const double fall = num(fft, "fall");
    const double release = fall <= 0 ? 1 : 1 - std::pow(0.0005, dt * (1.05 - fall) * 2);
    state.level = level >= state.level ? level : state.level + (level - state.level) * release;
    const std::string response = str(fft, "response");
    if (response == "up" || response == "down") {
      normalized = response == "up" ? state.level : 1 - state.level;
      state.phase = normalized;
    } else {
      state.travel += dt * state.level * 2 * (response == "speed-" ? -1 : 1) / std::max(0.01, num(&animation, "duration") / 4);
      const Folded folded = foldPhase(animation, state.travel);
      state.phase = folded.phase;
      normalized = shapeValue(animation, folded.phase, folded.cycle);
    }
  } else {
    double travel;
    if (mode == "bpm" && context.beat && finite(*context.beat)) {
      // Lock to the beat grid; speed/direction changes re-anchor without a jump.
      const double beatRate = rate / num(&animation, "beats");
      if (!state.beatOrigin || !state.rate || *state.rate != beatRate) {
        state.beatOrigin = State::Origin{*context.beat, state.travel};
        state.rate = beatRate;
      }
      travel = state.beatOrigin->travel + (*context.beat - state.beatOrigin->beat) * beatRate;
      state.travel = travel;
    } else {
      state.travel += dt * rate / num(&animation, "duration");
      travel = state.travel;
    }
    if (str(&animation, "loop") == "once") state.travel = travel = direction < 0 ? clamp(travel, -1, 0) : clamp(travel, 0, 1);
    const Folded folded = foldPhase(animation, direction < 0 && str(&animation, "loop") != "pingpong" ? 1 + travel : travel);
    state.phase = folded.phase;
    normalized = shapeValue(animation, folded.phase, folded.cycle);
  }
  return outputValue(animation, normalized);
}

namespace {
struct Walk {
  std::string scope;
  Value* owner;
  Value* panel;
  std::optional<double> position;
  std::string clipId, layerId, groupId;
};
std::vector<Walk> owners(Value& project, const Value& frames) {
  std::vector<Walk> out;
  auto runOwner = [&](const std::string& scope, Value& owner, Walk context) {
    context.scope = scope;
    context.owner = &owner;
    context.panel = &owner;
    out.push_back(context);
    for (const char* list : {"effects", "audioEffects"}) {
      Value* items = const_cast<Value*>(get(&owner, list));
      Array* array = items ? json::mutableArray(*items) : nullptr;
      if (!array) continue;
      for (Value& effect : *array) {
        Walk e = context;
        e.scope = std::string(list) == "effects" ? "effect" : "audiofx";
        e.owner = &effect;
        e.panel = &owner;
        out.push_back(e);
      }
    }
  };
  runOwner("composition", project, Walk{});
  if (Value* groups = const_cast<Value*>(get(&project, "groups")); groups && groups->isArray())
    for (Value& group : *json::mutableArray(*groups)) { Walk c; c.groupId = str(&group, "id"); runOwner("group", group, c); }
  std::map<std::string, Value*> clips, layers;
  if (Value* list = const_cast<Value*>(get(&project, "layers")); list && list->isArray())
    for (Value& layer : *json::mutableArray(*list)) {
      layers[str(&layer, "id")] = &layer;
      Walk c;
      c.layerId = str(&layer, "id");
      c.groupId = str(&layer, "groupId");
      runOwner("layer", layer, c);
      if (Value* map = const_cast<Value*>(get(&layer, "clips")); map && map->isObject())
        for (auto& [deck, row] : *json::mutableObject(*map)) { (void)deck; if (Array* slots = json::mutableArray(row)) for (Value& clip : *slots) if (clip.isObject()) clips[str(&clip, "id")] = &clip; }
    }
  std::set<std::string> seen;
  if (frames.isArray())
    for (const Value& frame : frames.asArray()) {
      const std::string clipId = str(&frame, "clipId");
      const Value* incoming = get(&frame, "transitionIncoming");
      if (clipId.empty() || seen.count(clipId) || (incoming && incoming->isBool() && !incoming->asBool())) continue;
      seen.insert(clipId);
      const auto clip = clips.find(clipId);
      if (clip == clips.end()) continue;
      Walk c;
      c.position = num(&frame, "position");
      c.clipId = clipId;
      c.layerId = str(&frame, "layerId");
      const auto layer = layers.find(c.layerId);
      c.groupId = layer != layers.end() ? str(layer->second, "groupId") : "";
      runOwner("clip", *clip->second, c);
    }
  return out;
}
std::string spectrumKey(const std::string& source, const Walk& walk) {
  const std::string id = source == "clip" ? walk.clipId : source == "layer" ? walk.layerId : source == "group" ? walk.groupId : "";
  return source + "|" + id;
}
}  // namespace

std::vector<std::pair<std::string, std::string>> animationSpectrumRequests(const Value& project, const Value& frames) {
  Value copy = json::parse(json::serialize(project));
  std::vector<std::pair<std::string, std::string>> out;
  std::set<std::string> seen;
  for (const Walk& walk : owners(copy, frames)) {
    const Value* animations = get(walk.owner, "animations");
    if (!animations || !animations->isObject()) continue;
    for (const auto& [key, animation] : animations->asObject()) {
      (void)key;
      if (str(&animation, "mode") != "fft") continue;
      const std::string source = str(get(&animation, "fft"), "source");
      const std::string full = spectrumKey(source, walk);
      if (!seen.insert(full).second) continue;
      out.emplace_back(source, full.substr(full.find('|') + 1));
    }
  }
  return out;
}

int applyAnimations(Value& project, const Value& frames, Animator& animator, double dt, double beat, const Spectra& spectra) {
  int count = 0;
  for (const Walk& walk : owners(project, frames)) {
    const Value* animationsValue = get(walk.owner, "animations");
    if (!animationsValue || !animationsValue->isObject()) continue;
    const Object animations = animationsValue->asObject();  // writes below may touch the owner
    for (const auto& [key, animation] : animations) {
      Animator::Context context;
      context.dt = dt;
      context.beat = beat;
      context.clipPosition = walk.position;
      const Value* dashboard = get(walk.panel, "dashboard");
      const double dialIndex = num(&animation, "dial");
      const Value* dial = dashboard && dashboard->isArray() && dialIndex >= 0 && dialIndex < dashboard->asArray().size() ? get(&dashboard->asArray()[static_cast<std::size_t>(dialIndex)], "value") : nullptr;
      context.dial = dial && !dial->isNull() ? *dial : Value(0);
      const auto found = spectra.bands.find(spectrumKey(str(get(&animation, "fft"), "source"), walk));
      context.spectrum = found != spectra.bands.end() ? &found->second : nullptr;
      const Value* tag = get(&animation, "$animation");
      const int id = tag && tag->isNumber() ? static_cast<int>(tag->asNumber()) : -1;
      const Value value = animator.evaluate(id, animation, context);
      writeOwner(walk.scope, *walk.owner, key, value);
      count++;
    }
  }
  return count;
}

bool assignDashboard(Value& target, const std::string& scope, const Value& index, const Value& key) {
  if (!index.isNumber() || index.asNumber() != std::floor(index.asNumber()) || index.asNumber() < 0 || index.asNumber() >= 8) return false;
  const auto parameter = dashboardParameter(scope, &key);
  if (!parameter) return false;
  const auto [minimum, maximum] = *parameter;
  Object* o = json::mutableObject(target);
  Value& dashboard = (*o)["dashboard"];
  if (!dashboard.isArray()) dashboard = Array{};
  Array& dials = *json::mutableArray(dashboard);
  const auto i = static_cast<std::size_t>(index.asNumber());
  while (dials.size() <= i) dials.push_back(Value());
  dials[i] = Object{{"key", key}, {"value", clamp((num(&target, key.asString().c_str()) - minimum) / (maximum - minimum))}};
  return true;
}

bool moveDashboard(Value& target, const std::string& scope, const Value& index, const Value& value) {
  Value* dashboard = const_cast<Value*>(get(&target, "dashboard"));
  if (!dashboard || !dashboard->isArray() || !index.isNumber() || index.asNumber() < 0 || index.asNumber() >= dashboard->asArray().size() || index.asNumber() != std::floor(index.asNumber())) return false;
  Value& dial = (*json::mutableArray(*dashboard))[static_cast<std::size_t>(index.asNumber())];
  const auto parameter = dashboardParameter(scope, get(&dial, "key"));
  if (!parameter || !value.isNumber() || !std::isfinite(value.asNumber())) return false;
  const auto [minimum, maximum] = *parameter;
  const double v = clamp(value.asNumber());
  (*json::mutableObject(dial))["value"] = v;
  (*json::mutableObject(target))[str(&dial, "key")] = minimum + (maximum - minimum) * v;
  return true;
}

void syncDashboard(Value& target, const std::string& scope, const Value& key) {
  const auto parameter = dashboardParameter(scope, &key);
  if (!parameter) return;
  const auto [minimum, maximum] = *parameter;
  Value* dashboard = const_cast<Value*>(get(&target, "dashboard"));
  if (!dashboard || !dashboard->isArray()) return;
  for (Value& dial : *json::mutableArray(*dashboard))
    if (dial.isObject() && get(&dial, "key") && get(&dial, "key")->isString() && get(&dial, "key")->asString() == key.asString())
      (*json::mutableObject(dial))["value"] = clamp((num(&target, key.asString().c_str()) - minimum) / (maximum - minimum));
}

}  // namespace prism::logic
