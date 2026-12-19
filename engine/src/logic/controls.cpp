#include "logic/controls.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <regex>

#include "logic/composition.h"

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

const Value* get(const Value* v, const char* key) { return v && v->isObject() ? v->find(key) : nullptr; }
bool finite(const Value& v) { return v.isNumber() && std::isfinite(v.asNumber()); }
double clamp(double value, double min = 0, double max = 1) { return std::min(max, std::max(min, value)); }
bool isInteger(const Value& v) { return finite(v) && v.asNumber() == std::floor(v.asNumber()); }
bool scalar(const Array& args) { return args.size() == 1 && finite(args[0]); }
bool integerIn(const Array& args, std::initializer_list<double> values) {
  return args.size() == 1 && isInteger(args[0]) && std::find(values.begin(), values.end(), args[0].asNumber()) != values.end();
}
bool triggered(const Array& args) { return integerIn(args, {1}); }
bool toggle(const Array& args) { return integerIn(args, {0, 1}); }
bool numericText(const Value& v) {
  static const std::regex pattern(R"(^[-+]?(?:\d+\.?\d*|\.\d+)(?:e[-+]?\d+)?$)", std::regex::icase);
  if (!v.isString() || v.asString().size() > 64) return false;
  std::string s = v.asString();
  const auto first = s.find_first_not_of(" \t\n\r\f\v"), last = s.find_last_not_of(" \t\n\r\f\v");
  if (first == std::string::npos) return false;
  s = s.substr(first, last - first + 1);
  return std::regex_match(s, pattern) && std::isfinite(std::strtod(s.c_str(), nullptr));
}
double textNumber(const Value& v) { return std::strtod(v.asString().c_str(), nullptr); }
void set(Value& target, const std::string& key, Value value) { (*json::mutableObject(target))[key] = std::move(value); }
double num(const Value* v, const char* key) { const Value* f = get(v, key); return f && f->isNumber() ? f->asNumber() : NAN; }
std::string str(const Value* v, const char* key) { const Value* f = get(v, key); return f && f->isString() ? f->asString() : ""; }
bool truthyTransport(const Value& context) { const Value* t = get(&context, "transport"); return t && t->isBool() && t->asBool(); }
// String length in UTF-16 units.
std::size_t units(const std::string& s) { std::size_t n = 0; for (std::size_t i = 0; i < s.size();) { const unsigned char c = static_cast<unsigned char>(s[i]); const std::size_t l = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4; n += l == 4 ? 2 : 1; i += l; } return n; }
bool flag(const Value& context, const char* name) {
  const Value* callbacks = get(&context, "callbacks");
  const Value* f = get(callbacks, name);
  return f && f->isBool() && f->asBool();
}

struct Run {
  Value& project;
  const Value& context;
  Array actions;
};

bool parameter(Value& target, const std::string& key, const Array& args, const std::string& property, const std::function<double(double)>& fromNormalized,
               const std::function<double(double)>& fromText) {
  if (property == "values" && scalar(args)) { set(target, key, fromNormalized(clamp(args[0].asNumber()))); return true; }
  if (property == "textvalue" && args.size() == 1 && numericText(args[0]) && fromText) { set(target, key, fromText(textNumber(args[0]))); return true; }
  return false;
}

// activeClipVoices(): layers whose active clip is this clip and whose transport state plays it.
std::vector<std::string> activeClipVoices(Run& run, const Value& clip) {
  std::vector<std::string> out;
  if (!truthyTransport(run.context)) return out;
  const std::string clipId = str(&clip, "id");
  const Value* states = get(&run.context, "states");
  if (const Value* layers = get(&run.project, "layers"); layers && layers->isArray())
    for (const Value& layer : layers->asArray()) {
      if (str(&layer, "activeClipId") != clipId || clipId.empty()) continue;
      const Value* state = get(states, str(&layer, "id").c_str());
      if (state && str(state, "clipId") == clipId) out.push_back(str(&layer, "id"));
    }
  return out;
}

void resumeCompletedVoices(Run& run, const Value& clip) {
  const Value* states = get(&run.context, "states");
  for (const std::string& layerId : activeClipVoices(run, clip)) {
    const Value* state = get(states, layerId.c_str());
    const Value* completed = get(state, "completed");
    if (completed && completed->isBool() && completed->asBool()) run.actions.push_back(Array{"seek", layerId, num(state, "position")});
  }
}

bool position(Run& run, Value& clip, const std::string& property, const Array& args) {
  if (property == "values" || property == "textvalue") {
    const auto voices = activeClipVoices(run, clip);
    if (voices.empty()) return false;
    // Every voice of the clip moves (transport.seek succeeds for each, as each plays it).
    auto seek = [&](double position) { for (const auto& layerId : voices) run.actions.push_back(Array{"seek", layerId, position}); return true; };
    if (property == "textvalue") {
      if (args.size() != 1 || !numericText(args[0])) return false;
      return seek(clamp(textNumber(args[0]) / (num(&clip, "duration") * 1000)));
    }
    if ((args.size() != 1 && args.size() != 3) || !std::all_of(args.begin(), args.end(), [](const Value& v) { return finite(v); })) return false;
    if (args.size() == 3) {
      const double start = clamp(args[0].asNumber()), current = clamp(args[1].asNumber()), end = clamp(args[2].asNumber());
      if (start >= end || current < start || current > end) return false;
      set(clip, "inPoint", start);
      set(clip, "outPoint", end);
      return seek(current);
    }
    return seek(clamp(args[0].asNumber()));
  }
  if (property == "direction" && integerIn(args, {0, 1, 2, 3})) {
    const double value = args[0].asNumber();
    if (value == 2) set(clip, "paused", true);
    else {
      set(clip, "paused", false);
      set(clip, "random", value == 3);
      if (value == 3 && num(&clip, "direction") == 0) set(clip, "direction", 1);
      if (value != 3) {
        set(clip, "direction", value == 0 ? -1 : 1);
        if (str(&clip, "loop") == "random") set(clip, "loop", "loop");
      }
      resumeCompletedVoices(run, clip);
    }
    return true;
  }
  if (property == "speed" && scalar(args)) { set(clip, "speed", clamp(args[0].asNumber())); return true; }
  if (property == "playmode" && integerIn(args, {0, 1, 2})) {
    const char* modes[] = {"once", "loop", "pingpong"};
    set(clip, "loop", modes[static_cast<int>(args[0].asNumber())]);
    if (args[0].asNumber() != 0) resumeCompletedVoices(run, clip);
    return true;
  }
  if (property == "playmodeaway" && integerIn(args, {0, 1})) { set(clip, "trigger", args[0].asNumber() == 0 ? "restart" : "continue"); return true; }
  return false;
}

bool mediaParameter(Run& run, Value& target, const std::string& scope, const std::string& group, const std::string& name, const std::string& property, const Array& args) {
  if (scope == "clip" && name == "position") return position(run, target, property, args);
  if (group == "audio") {
    if (name == "pan") return parameter(target, "pan", args, property, [](double v) { return 2 * v - 1; }, [](double v) { return clamp(v, -1, 1); });
    if (name == "volume") {
      if (scope == "layer") return parameter(target, "volume", args, property, [](double v) { return v; }, [](double v) { return clamp(v); });
      return parameter(target, scope == "composition" ? "masterVolume" : "volume", args, property, [](double v) { return std::pow(10, (-40 + 52 * v) / 20); },
                       [](double v) { return std::pow(10, clamp(v, -40, 12) / 20); });
    }
    return false;
  }
  if (scope == "composition" && name == "fadeout") return parameter(target, "masterOpacity", args, property, [](double v) { return v; }, [](double v) { return clamp(v); });
  if (scope != "composition" && name == "opacity") return parameter(target, "opacity", args, property, [](double v) { return v; }, [](double v) { return clamp(v); });
  if (name == "scale") return parameter(target, "scale", args, property, [](double v) { return v * 10; }, [](double v) { return clamp(v, 0, 1000) / 100; });
  if (name == "rotatex" || name == "rotatey" || name == "rotatez") {
    const std::string key = name == "rotatex" ? "rotationX" : name == "rotatey" ? "rotationY" : "rotation";
    return parameter(target, key, args, property, [](double v) { return v * 360 - 180; }, [](double v) { return clamp(v, -180, 180); });
  }
  if (scope != "composition" && (name == "anchorx" || name == "anchory" || name == "anchorz")) {
    const std::string key = name == "anchorx" ? "anchorX" : name == "anchory" ? "anchorY" : "anchorZ";
    return parameter(target, key, args, property, [](double v) { return v * 4096 - 2048; }, [](double v) { return clamp(v, -2048, 2048); });
  }
  if (scope == "clip" && (name == "width" || name == "height")) return parameter(target, name, args, property, [](double v) { return v * 4096; }, [](double v) { return clamp(v, 0, 4096); });
  if (scope != "composition" && (name == "positionx" || name == "positiony")) {
    const double dimension = num(&run.project, name == "positionx" ? "width" : "height");
    return parameter(target, name == "positionx" ? "x" : "y", args, property, [dimension](double v) { return (v * 8192 - 4096) / dimension; },
                     [dimension](double v) { return clamp(v, -4096, 4096) / dimension; });
  }
  return false;
}

bool effectParameter(Value& target, const std::string& group, std::size_t index, const std::string& property, const Array& args) {
  if (group != "video") return false;
  Value* effects = const_cast<Value*>(get(&target, "effects"));
  if (!effects || !effects->isArray() || index >= effects->asArray().size()) return false;
  Value& effect = (*json::mutableArray(*effects))[index];
  if (!effect.isObject() || property != "bypassed" || !toggle(args)) return false;
  set(effect, "enabled", args[0].asNumber() == 0);
  return true;
}

Value* clipById(Value& project, const std::string& id) {
  Value* layers = const_cast<Value*>(get(&project, "layers"));
  if (!layers || !layers->isArray()) return nullptr;
  for (Value& layer : *json::mutableArray(*layers)) {
    Value* clips = const_cast<Value*>(get(&layer, "clips"));
    if (!clips || !clips->isObject()) continue;
    for (auto& [deck, row] : *json::mutableObject(*clips)) {
      (void)deck;
      if (Array* slots = json::mutableArray(row)) for (Value& clip : *slots) if (clip.isObject() && str(&clip, "id") == id) return &clip;
    }
  }
  return nullptr;
}

bool apply(Run& run, const Value& message) {
  if (!message.isObject()) return false;
  const Value* addressValue = message.find("address");
  if (!addressValue || addressValue->isNull()) addressValue = message.find("path");
  static const std::regex pattern(R"(^/(?:composition|layer[1-9]\d*|track[1-9]\d*)(?:/[a-z0-9]+)+$)");
  if (!addressValue || !addressValue->isString() || addressValue->asString().size() > 512 || !std::regex_match(addressValue->asString(), pattern)) return false;
  // values(): args, or [value], or []; at most three, { value } unwrapped.
  Array args;
  if (const Value* list = message.find("args")) {
    if (!list->isArray() || list->asArray().size() > 3) return false;
    for (const Value& arg : list->asArray()) args.push_back(arg.isObject() && arg.find("value") ? *arg.find("value") : arg);
  } else if (const Value* value = message.find("value")) {
    args.push_back(value->isObject() && value->find("value") ? *value->find("value") : *value);
  }
  std::vector<std::string> parts;
  {
    const std::string& address = addressValue->asString();
    std::size_t start = 1;
    while (start <= address.size()) {
      const std::size_t slash = address.find('/', start);
      parts.push_back(address.substr(start, slash == std::string::npos ? std::string::npos : slash - start));
      if (slash == std::string::npos) break;
      start = slash + 1;
    }
  }
  Value& project = run.project;
  const bool transport = truthyTransport(run.context);
  const std::string selectedDeck = str(&project, "selectedDeckId");
  Array* layers = json::mutableArray(*const_cast<Value*>(get(&project, "layers")));
  static const std::regex trackPattern(R"(^track([1-9]\d*)$)"), layerPattern(R"(^layer([1-9]\d*)$)"), clipPattern(R"(^clip([1-9]\d*)$)"), effectPattern(R"(^effect([1-9]\d*)$)");
  std::smatch match;
  if (std::regex_match(parts[0], match, trackPattern)) {
    const double index = std::stod(match[1].str()) - 1;
    if (parts.size() != 2 || parts[1] != "connect" || !triggered(args) || index >= 64 || !flag(run.context, "triggerColumn")) return false;
    bool any = false;
    for (const Value& layer : *layers)
      if (!visibleSlot(project, *get(&layer, "id"), Value(selectedDeck), index).find("clipId")->isNull()) { any = true; break; }
    if (!any) return false;
    run.actions.push_back(Array{"triggerColumn", index});
    return true;
  }
  Value* target = &project;
  Value* layer = nullptr;
  std::string scope = "composition";
  std::size_t offset = 1;
  if (parts[0] != "composition") {
    if (!std::regex_match(parts[0], match, layerPattern)) return false;
    const double index = std::stod(match[1].str()) - 1;
    if (index >= layers->size()) return false;
    layer = &(*layers)[static_cast<std::size_t>(index)];
    target = layer;
    scope = "layer";
    if (parts.size() > 1 && std::regex_match(parts[1], match, clipPattern)) {
      const Value visible = visibleSlot(project, *get(layer, "id"), Value(selectedDeck), std::stod(match[1].str()) - 1);
      const Value* clipId = visible.find("clipId");
      if (!clipId || clipId->isNull()) return false;
      target = clipById(project, clipId->asString());
      if (!target) return false;
      scope = "clip";
      offset = 2;
    }
  }
  const std::vector<std::string> tail(parts.begin() + static_cast<std::ptrdiff_t>(std::min(offset, parts.size())), parts.end());
  if (tail.size() == 1) {
    const std::string& property = tail[0];
    if (property == "name" && scope != "composition" && args.size() == 1 && args[0].isString() && units(args[0].asString()) <= 256) { set(*target, "name", args[0]); return true; }
    if (property == "bypassed" && scope != "clip" && toggle(args)) { set(*target, "bypass", args[0].asNumber() == 1); return true; }
    if (scope == "composition" && property == "disconnectall" && triggered(args) && transport) {
      for (const Value& item : *layers) run.actions.push_back(Array{"stopLayer", *get(&item, "id")});
      return true;
    }
    if (scope == "layer") {
      if (property == "solo" && toggle(args)) { set(*layer, "solo", args[0].asNumber() == 1); return true; }
      if (property == "group" && integerIn(args, {0, 1, 2})) { const char* groups[] = {"none", "A", "B"}; set(*layer, "group", groups[static_cast<int>(args[0].asNumber())]); return true; }
      if (!triggered(args)) return false;
      if (property == "select" && flag(run.context, "selectLayer")) { run.actions.push_back(Array{"selectLayer", *get(layer, "id")}); return true; }
      if (property == "clear" && transport) { run.actions.push_back(Array{"stopLayer", *get(layer, "id")}); return true; }
      if (property == "moveup" || property == "movedown") {
        const std::size_t index = static_cast<std::size_t>(layer - layers->data());
        const std::ptrdiff_t next = static_cast<std::ptrdiff_t>(index) + (property == "moveup" ? 1 : -1);
        if (next >= 0 && next < static_cast<std::ptrdiff_t>(layers->size())) std::swap((*layers)[index], (*layers)[static_cast<std::size_t>(next)]);
        return true;
      }
    }
    if (scope == "clip") {
      if (property == "preview" && triggered(args) && flag(run.context, "selectClip")) { run.actions.push_back(Array{"selectClip", *get(target, "id")}); return true; }
      if (property == "connect" && toggle(args)) {
        if (args[0].asNumber() == 1 && flag(run.context, "triggerClip")) { run.actions.push_back(Array{"triggerClip", *get(layer, "id"), *get(target, "id")}); return true; }
        if (args[0].asNumber() == 0 && transport) {
          // The release edge of the connect button: piano clips stop.
          run.actions.push_back(Array{"releaseClip", *get(layer, "id"), *get(target, "id")});
          return true;
        }
      }
    }
    return false;
  }
  if (tail.empty() || (tail[0] != "audio" && tail[0] != "video")) return false;
  if (tail.size() > 1 && std::regex_match(tail[1], match, effectPattern)) return tail.size() == 3 ? effectParameter(*target, tail[0], static_cast<std::size_t>(std::stod(match[1].str()) - 1), tail[2], args) : false;
  if (tail.size() != 3) return false;
  return mediaParameter(run, *target, scope, tail[0], tail[1], tail[2], args);
}
}  // namespace

Value applyOSC(Value& project, const Value& message, const Value& context) {
  if (!project.isObject() || !get(&project, "layers") || !get(&project, "layers")->isArray()) return Object{{"handled", false}, {"actions", Array{}}};
  Run run{project, context, {}};
  const bool handled = apply(run, message);
  return Object{{"handled", handled}, {"actions", handled ? run.actions : Array{}}};
}

}  // namespace prism::logic
