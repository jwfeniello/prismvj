// The spec binding (docs/cpp-port-plan.md, "A spec binding for pure logic"):
// the C++ ports of pure-logic modules behind the JavaScript API of the
// originals, so their test files run unchanged against both
// implementations (PRISM_IMPL=native). One entry point, call(name, argsJson),
// takes and returns JSON; native/spec/*.mjs wrap it in the original module
// shapes (typed arrays, closures, error classes).
#include <node_api.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string>

#include "logic/animation.h"
#include "logic/composition.h"
#include "logic/apc.h"
#include "logic/apc_manager.h"
#include "logic/controls.h"
#include "logic/osc.h"
#include "logic/model.h"
#include "logic/registry.h"
#include "logic/prolink.h"
#include "logic/prolink_client.h"
#include "logic/shortcuts.h"
#include "logic/smpte.h"
#include "logic/hap_convert.h"
#include "logic/isf_parse.h"
#include "logic/transport.h"
#include "logic/track_triggers.h"
#include "output/dmx.h"
#include "output/dmx_packets.h"
#include "output/geometry.h"
#include "output/geometry_json.h"
#include "output/dmx_input.h"
#include "output/output_model.h"
#include "protocol/json.h"
#if defined(_MSC_VER) && !_HAS_EXCEPTIONS
#error "Build with _HAS_EXCEPTIONS=1: without it std::exception does not copy its message (see binding.gyp)."
#endif

namespace {

using prism::json::Array;
using prism::json::Object;
using prism::json::Value;
namespace out = prism::output;

const Value kNull;
using namespace prism::output::fromjson;
const Value& arg(const Array& args, std::size_t index) { return index < args.size() ? args[index] : kNull; }

// ---- Back to JSON ----
Value toJson(out::Point p) { return Object{{"x", p.x}, {"y", p.y}}; }
Value toJson(const std::vector<out::Point>& list) {
  Array result;
  for (const auto& p : list) result.push_back(toJson(p));
  return result;
}
Value toJson(const std::vector<double>& list) {
  Array result;
  for (double v : list) result.push_back(v);
  return result;
}
Value toJson(const out::Mat3& m) { return toJson(std::vector<double>(m.begin(), m.end())); }
Value toJson(const out::Rect& r) { return Object{{"x", r.x}, {"y", r.y}, {"width", r.width}, {"height", r.height}}; }
Value indices(const std::vector<std::uint32_t>& list) {
  Array result;
  for (auto v : list) result.push_back(static_cast<double>(v));
  return result;
}

// The optional binary argument of the current call (pixels, DMX data).
struct Binary {
  const std::uint8_t* data = nullptr;
  std::size_t length = 0;
};
thread_local Binary gBinary;
// A binary result (Float32 samples, bytes) returned beside the JSON.
thread_local std::vector<std::uint8_t> gOutBinary;

namespace lg = prism::logic;
// Number(value) for JSON values; absent is undefined (NaN). The wrapper sends
// non-finite numbers as { "$number": "NaN" | "Infinity" | "-Infinity" }.
double jsNumber(const Value* v) {
  if (!v) return NAN;
  if (v->isNumber()) return v->asNumber();
  if (v->isNull()) return 0;
  if (v->isBool()) return v->asBool() ? 1 : 0;
  if (v->isString()) {
    std::string s = v->asString();
    const auto first = s.find_first_not_of(" \t\n\r\f\v"), last = s.find_last_not_of(" \t\n\r\f\v");
    if (first == std::string::npos) return 0;
    s = s.substr(first, last - first + 1);
    if (s == "Infinity" || s == "+Infinity") return INFINITY;
    if (s == "-Infinity") return -INFINITY;
    char* end = nullptr;
    const double d = std::strtod(s.c_str(), &end);
    return end && *end == 0 ? d : NAN;
  }
  if (v->isObject()) {
    if (const Value* tag = v->find("$number"); tag && tag->isString()) return tag->asString() == "Infinity" ? INFINITY : tag->asString() == "-Infinity" ? -INFINITY : NAN;
    return NAN;
  }
  if (v->isArray()) return v->asArray().empty() ? 0 : v->asArray().size() == 1 ? jsNumber(&v->asArray()[0]) : NAN;
  return NAN;
}
double jsNumber(const Value& object, const char* key) { return jsNumber(object.isObject() ? object.find(key) : nullptr); }
bool jsTruthy(const Value* v) {
  if (v && v->isObject() && v->find("$number")) return std::isinf(jsNumber(v));
  return truthy(v);
}
lg::Timecode looseTimecode(const Value& value, const Value* fpsDefault = nullptr, const Value* dropDefault = nullptr) {
  auto field = [&](const char* key, const Value* fallback) -> const Value* { const Value* f = value.isObject() ? value.find(key) : nullptr; return f ? f : fallback; };
  return lg::normalizeTimecode(jsNumber(field("hours", nullptr)), jsNumber(field("minutes", nullptr)), jsNumber(field("seconds", nullptr)), jsNumber(field("frames", nullptr)),
                               jsNumber(field("fps", fpsDefault)), jsTruthy(field("dropFrame", dropDefault)));
}
Value timecodeJson(const lg::Timecode& tc) {
  return Object{{"hours", tc.hours}, {"minutes", tc.minutes}, {"seconds", tc.seconds}, {"frames", tc.frames}, {"fps", tc.fps}, {"dropFrame", tc.dropFrame}};
}
// `dropFrame && dropCapable(fps)` yields the falsy argument itself (0, null, "").
Value keepFalsyDrop(Value timecode, const Value& dropFrame) {
  if (jsTruthy(&dropFrame) || dropFrame.isBool()) return timecode;
  Object object = timecode.asObject();
  object["dropFrame"] = dropFrame;
  return Value(object);
}
std::string jsString(const Value& v) {
  if (v.isNull()) return "";
  if (v.isString()) return v.asString();
  if (v.isNumber()) return prism::json::serialize(v);
  if (v.isBool()) return v.asBool() ? "true" : "false";
  return "[object Object]";
}
std::map<int, std::unique_ptr<lg::LtcDecoder>>& decoders() { static std::map<int, std::unique_ptr<lg::LtcDecoder>> table; return table; }
std::map<int, std::unique_ptr<lg::TimecodeClock>>& clocks() { static std::map<int, std::unique_ptr<lg::TimecodeClock>> table; return table; }
Value ltcFrameJson(const lg::LtcFrame& f) {
  return Object{{"hours", f.hours}, {"minutes", f.minutes}, {"seconds", f.seconds}, {"frames", f.frames}, {"fps", f.fps}, {"dropFrame", f.dropFrame}, {"colorFrame", f.colorFrame},
                {"userBits", static_cast<double>(f.userBits)}, {"sampleTime", f.sampleTime}, {"reverse", f.reverse}, {"measuredFps", f.measuredFps}};
}
Value snapshotJson(const lg::TimecodeClock::Snapshot& s) {
  return Object{{"locked", s.locked}, {"seconds", s.seconds}, {"timecode", s.timecode}, {"fps", s.fps}, {"dropFrame", s.dropFrame}, {"userBits", static_cast<double>(s.userBits)}, {"rate", s.rate}};
}
Value eventsJson(const std::vector<lg::TimecodeClock::Event>& events) {
  Array list;
  for (const auto& e : events) {
    if (e.name == "lock") { Object detail = snapshotJson(e.snapshot).asObject(); detail["jump"] = e.jump; list.push_back(Array{"lock", detail}); }
    else if (e.name == "unlock") list.push_back(Array{"unlock", Object{{"seconds", e.heldSeconds}}});
    else {
      Object detail = timecodeJson(e.timecode).asObject();
      detail["timecode"] = e.label;
      detail["seconds"] = e.frameStart;
      detail["userBits"] = static_cast<double>(e.userBits);
      detail["reverse"] = e.reverse;
      list.push_back(Array{"timecode", detail});
    }
  }
  return list;
}
void clockSettings(lg::TimecodeClock& clock, const Value& s) {
  const Value* fps = s.find("fps");
  clock.settings.fps = fps && fps->isString() && fps->asString() == "auto" ? 0 : jsNumber(fps);
  if (!std::isfinite(clock.settings.fps)) clock.settings.fps = 0;
  clock.settings.delayFrames = jsNumber(s.find("delayFrames"));
  clock.settings.offset = jsNumber(s.find("offset"));
  clock.settings.lockFrames = static_cast<int>(jsNumber(s.find("lockFrames")));
  clock.settings.jumpThreshold = jsNumber(s.find("jumpThreshold"));
  clock.settings.timeout = jsNumber(s.find("timeout"));
  clock.settings.offline = truthy(s.find("offline"));
}

bool isInteger(const Value& value) { return value.isNumber() && std::isfinite(value.asNumber()) && value.asNumber() == std::floor(value.asNumber()); }
std::map<int, std::unique_ptr<out::DmxSampler>>& samplers() {
  static std::map<int, std::unique_ptr<out::DmxSampler>> table;
  return table;
}
Value samplerStats(const out::DmxSampler& sampler) {
  return Object{{"builds", static_cast<double>(sampler.stats().builds)}, {"plans", static_cast<double>(sampler.stats().plans)}, {"frames", static_cast<double>(sampler.stats().frames)}};
}

// Byte arrays from JSON; null when the value is not a byte array (the wrapper
// passes null for anything that is not a Uint8Array).
std::optional<out::Bytes> byteList(const Value* value) {
  if (!value || !value->isArray()) return std::nullopt;
  out::Bytes bytes;
  for (const Value& item : value->asArray()) bytes.push_back(static_cast<std::uint8_t>(num(&item, 0)));
  return bytes;
}
Value bytesJson(const out::Bytes& bytes) {
  Array list;
  for (std::uint8_t b : bytes) list.push_back(static_cast<double>(b));
  return list;
}
double field(const Value& options, const char* key, double fallback) {
  const Value* v = options.find(key);
  if (!v || v->isNull()) return fallback;
  return v->isNumber() ? v->asNumber() : NAN;  // non-numbers fail the integer checks
}
std::string textField(const Value& options, const char* key, const std::string& fallback) {
  const Value* v = options.find(key);
  if (!v || v->isNull()) return fallback;
  if (v->isString()) return v->asString();
  if (v->isNumber()) return prism::json::serialize(*v);
  if (v->isBool()) return v->asBool() ? "true" : "false";
  return "[object Object]";
}

std::map<int, std::unique_ptr<lg::Animator>>& animators() { static std::map<int, std::unique_ptr<lg::Animator>> table; return table; }
std::vector<double> numberList(const Value& v) { std::vector<double> out; if (v.isArray()) for (const Value& x : v.asArray()) out.push_back(x.isNumber() ? x.asNumber() : NAN); return out; }
// ControllerManager: the JavaScript wrapper sends a snapshot of what the
// manager reads from the app with every call; actions and MIDI sends come back
// in order, each send with what to undo if the port refuses it.
std::map<int, std::unique_ptr<lg::ProLinkState>>& prolinks() { static std::map<int, std::unique_ptr<lg::ProLinkState>> table; return table; }
Value prolinkEvents(const lg::ProLinkState::Events& events) {
  static const char* kinds[] = {"state", "beat", "warning", "lookup", "announce"};
  Array out;
  for (const auto& e : events) {
    Object entry{{"kind", kinds[e.kind]}, {"body", e.body}};
    if (!e.packet.empty()) entry["packet"] = bytesJson(e.packet);
    out.push_back(entry);
  }
  return out;
}

std::map<int, std::unique_ptr<lg::ShortcutEngine>>& shortcutEngines() { static std::map<int, std::unique_ptr<lg::ShortcutEngine>> table; return table; }

std::map<int, std::unique_ptr<out::DmxInput>>& dmxInputs() { static std::map<int, std::unique_ptr<out::DmxInput>> table; return table; }
out::DmxInput& dmxInput(const Value& id) {
  const auto found = dmxInputs().find(static_cast<int>(jsNumber(&id)));
  if (found == dmxInputs().end()) throw std::out_of_range("Unknown DMX input.");
  return *found->second;
}

struct SnapshotHost : lg::ApcHost {
  Value snapshot;
  Array actions, sends, effects;
  int changed = 0;
  lg::ApcManager* manager = nullptr;
  const Value* get(const char* key) const { return snapshot.isObject() ? snapshot.find(key) : nullptr; }
  const Value& project() override { static const Value empty = Object{}; const Value* p = get("project"); return p ? *p : empty; }
  Value clipsOf(const Value& layer) override {
    const Value* clips = get("clips");
    const Value* id = layer.isObject() ? layer.find("id") : nullptr;
    const Value* list = clips && clips->isObject() && id && id->isString() ? clips->find(id->asString()) : nullptr;
    return list ? *list : Value(Array{});
  }
  Value layerState(const std::string& id) override { const Value* states = get("states"); const Value* s = states && states->isObject() ? states->find(id) : nullptr; return s ? *s : Value(); }
  Value selection() override { const Value* s = get("selection"); return s ? *s : Value(Object{}); }
  Value findClip(const Value&) override { const Value* f = get("found"); return f ? *f : Value(); }
  bool recording() override { const Value* r = get("recording"); return r && r->isBool() && r->asBool(); }
  bool isEnabled(const std::string& model) override { const Value* e = get("enabled"); const Value* v = e && e->isObject() ? e->find(model) : nullptr; return v && v->isBool() && v->asBool(); }
  void action(const std::string& name, Array args) override { Array entry{name}; for (auto& a : args) entry.push_back(std::move(a)); actions.push_back(entry); }
  void devicesChanged() override { ++changed; }
  bool send(int output, const std::vector<double>& message) override {
    const auto& e = manager->lastEffect();
    Array bytes;
    for (double b : message) bytes.push_back(b);
    sends.push_back(Array{output, bytes, static_cast<double>(effects.size())});
    effects.push_back(Object{{"device", e.device}, {"kind", static_cast<double>(e.kind)}, {"key", e.key}, {"previous", e.previous ? Value(*e.previous) : Value()}});
    return true;
  }
  std::string nowText() override { const Value* n = get("now"); return n && n->isString() ? n->asString() : "0"; }
};
struct ManagerEntry { SnapshotHost host; std::unique_ptr<lg::ApcManager> manager; };
std::map<int, std::unique_ptr<ManagerEntry>>& managers() { static std::map<int, std::unique_ptr<ManagerEntry>> table; return table; }
lg::ApcManager::SendEffect effectFrom(const Value& v) {
  lg::ApcManager::SendEffect e;
  e.device = v.isObject() && v.find("device") && v.find("device")->isString() ? v.find("device")->asString() : "";
  e.kind = static_cast<lg::ApcManager::SendEffect::Kind>(static_cast<int>(jsNumber(v, "kind")));
  e.key = v.isObject() && v.find("key") && v.find("key")->isString() ? v.find("key")->asString() : "";
  if (const Value* p = v.isObject() ? v.find("previous") : nullptr; p && p->isNumber()) e.previous = p->asNumber();
  return e;
}
std::vector<lg::MidiPortInfo> portList(const Value& list) {
  std::vector<lg::MidiPortInfo> out;
  if (list.isArray())
    for (const Value& p : list.asArray()) {
      lg::MidiPortInfo port;
      port.uid = static_cast<int>(jsNumber(p, "uid"));
      const Value* name = p.find("name");
      port.hasName = name && name->isString();
      port.name = port.hasName ? name->asString() : "";
      if (const Value* id = p.find("id"); id && id->isString()) port.id = id->asString();
      if (const Value* live = p.find("live"); live && live->isBool()) port.live = live->asBool();
      out.push_back(port);
    }
  return out;
}

std::map<int, std::unique_ptr<lg::Transport>>& transports() { static std::map<int, std::unique_ptr<lg::Transport>> table; return table; }
// The fields Transport changes on the live project, by owner, for patching the
// caller's objects after a call.
std::map<std::string, std::string> mutableFields(const Value& project) {
  std::map<std::string, std::string> out;
  if (const Value* pin = project.find("directionPin")) out["p|directionPin"] = prism::json::serialize(*pin);
  const Value* layers = project.find("layers");
  if (!layers || !layers->isArray()) return out;
  for (const Value& layer : layers->asArray()) {
    const Value* id = layer.find("id");
    if (!id || !id->isString()) continue;
    const Value* active = layer.find("activeClipId");
    out["l|" + id->asString() + "|activeClipId"] = active ? prism::json::serialize(*active) : "undefined";
    const Value* clips = layer.find("clips");
    if (!clips || !clips->isObject()) continue;
    for (const auto& [deck, row] : clips->asObject()) {
      (void)deck;
      if (!row.isArray()) continue;
      for (const Value& clip : row.asArray()) {
        const Value* cid = clip.isObject() ? clip.find("id") : nullptr;
        if (!cid || !cid->isString()) continue;
        for (const char* key : {"paused", "direction", "random", "loop", "cues", "beatLoop"}) {
          const Value* v = clip.find(key);
          out["c|" + cid->asString() + "|" + key] = v ? prism::json::serialize(*v) : "undefined";
        }
      }
    }
  }
  return out;
}
Array patches(const std::map<std::string, std::string>& before, const Value& project) {
  Array out;
  for (const auto& [key, value] : mutableFields(project)) {
    const auto old = before.find(key);
    if (old != before.end() && old->second == value) continue;
    const auto first = key.find('|');
    const std::string owner = key.substr(0, first);
    const auto second = key.find('|', first + 1);
    const std::string id = owner == "p" ? "" : key.substr(first + 1, second - first - 1);
    const std::string field = owner == "p" ? key.substr(first + 1) : key.substr(second + 1);
    out.push_back(Object{{"owner", owner}, {"id", id}, {"key", field}, {"value", value == "undefined" ? Value() : prism::json::parse(value)}});
  }
  return out;
}

using Function = std::function<Value(const Array&)>;
const std::map<std::string, Function>& functions() {
  static const std::map<std::string, Function> table{
      // geometry.js
      {"solveLinear", [](const Array& a) {
         std::vector<std::vector<double>> rows;
         if (arg(a, 0).isArray()) for (const Value& row : arg(a, 0).asArray()) rows.push_back(numbers(row));
         const auto result = out::solveLinear(rows, numbers(arg(a, 1)));
         return result ? toJson(*result) : Value();
       }},
      {"homographyFromPoints", [](const Array& a) {
         if (!arg(a, 0).isArray() || !arg(a, 1).isArray()) return Value();
         const auto h = out::homographyFromPoints(points(arg(a, 0)), points(arg(a, 1)));
         return h ? toJson(*h) : Value();
       }},
      {"quadHomography", [](const Array& a) { const auto h = out::quadHomography(points(arg(a, 0))); return h ? toJson(*h) : Value(); }},
      {"applyHomography", [](const Array& a) { return toJson(out::applyHomography(matrix(arg(a, 0)), num(&arg(a, 1)), num(&arg(a, 2)))); }},
      {"multiplyMat3", [](const Array& a) { return toJson(out::multiplyMat3(matrix(arg(a, 0)), matrix(arg(a, 1)))); }},
      {"invertHomography", [](const Array& a) { const auto h = out::invertHomography(matrix(arg(a, 0))); return h ? toJson(*h) : Value(); }},
      {"warpTangents", [](const Array& a) {
         const auto w = warp(&arg(a, 0));
         if (!w) return Value(Object{{"hu", Array{}}, {"hv", Array{}}});
         const auto t = out::warpTangents(*w);
         return Value(Object{{"hu", toJson(t.hu)}, {"hv", toJson(t.hv)}});
       }},
      {"evaluateWarp", [](const Array& a) {
         const auto w = warp(&arg(a, 0));
         return toJson(out::createWarpEvaluator(w ? &*w : nullptr)(num(&arg(a, 1)), num(&arg(a, 2))));
       }},
      {"evaluateWarpMany", [](const Array& a) {
         // createWarpEvaluator(): one evaluator for a batch of (u, v) pairs.
         const auto w = warp(&arg(a, 0));
         const auto evaluate = out::createWarpEvaluator(w ? &*w : nullptr);
         const auto uv = numbers(arg(a, 1));
         std::vector<out::Point> result;
         for (std::size_t i = 0; i + 1 < uv.size(); i += 2) result.push_back(evaluate(uv[i], uv[i + 1]));
         return toJson(result);
       }},
      {"inputPoint", [](const Array& a) { return toJson(out::inputPoint(sliceInput(arg(a, 0)), num(&arg(a, 1)), num(&arg(a, 2)))); }},
      {"rectToPolygon", [](const Array& a) { return toJson(out::rectToPolygon(rect(arg(a, 0)), num(&arg(a, 1), 0))); }},
      {"polygonBounds", [](const Array& a) { return toJson(out::polygonBounds(points(arg(a, 0)))); }},
      {"polygonArea", [](const Array& a) { return Value(out::polygonArea(points(arg(a, 0)))); }},
      {"pointInPolygon", [](const Array& a) { return Value(out::pointInPolygon(point(arg(a, 0)), points(arg(a, 1)))); }},
      {"segmentsIntersect", [](const Array& a) { return Value(out::segmentsIntersect(point(arg(a, 0)), point(arg(a, 1)), point(arg(a, 2)), point(arg(a, 3)))); }},
      {"isSimplePolygon", [](const Array& a) { return Value(out::isSimplePolygon(points(arg(a, 0)))); }},
      {"triangulate", [](const Array& a) { const auto t = out::triangulate(points(arg(a, 0))); return t ? indices(*t) : Value(); }},
      {"triangleArea", [](const Array& a) {
         std::vector<std::uint32_t> list;
         for (double v : numbers(arg(a, 1))) list.push_back(static_cast<std::uint32_t>(v));
         return Value(out::triangleArea(points(arg(a, 0)), list));
       }},
      {"flattenPath", [](const Array& a) {
         const std::string mode = arg(a, 1).isString() ? arg(a, 1).asString() : "linear";
         return toJson(out::flattenPath(pathPoints(arg(a, 0)), mode, static_cast<int>(num(&arg(a, 2), 16))));
       }},
      {"snapValue", [](const Array& a) {
         const auto s = out::snapValue(num(&arg(a, 0)), numbers(arg(a, 1)), num(&arg(a, 2)));
         return Value(Object{{"value", s.value}, {"snapped", s.snapped}});
       }},
      {"snapPoint", [](const Array& a) {
         const Value& o = arg(a, 1);
         return toJson(out::snapPoint(point(arg(a, 0)), o.find("xs") ? numbers(*o.find("xs")) : std::vector<double>{}, o.find("ys") ? numbers(*o.find("ys")) : std::vector<double>{}, num(o, "threshold", 8)));
       }},
      {"snapRect", [](const Array& a) {
         // { ...rect, x, y }: other fields of the rect stay.
         const Value& o = arg(a, 1);
         const auto r = out::snapRect(rect(arg(a, 0)), o.find("xs") ? numbers(*o.find("xs")) : std::vector<double>{}, o.find("ys") ? numbers(*o.find("ys")) : std::vector<double>{}, num(o, "threshold", 8));
         Object result = arg(a, 0).isObject() ? arg(a, 0).asObject() : Object{};
         result["x"] = r.x;
         result["y"] = r.y;
         return Value(result);
       }},
      {"roundTo", [](const Array& a) { return Value(out::roundTo(num(&arg(a, 0)), num(&arg(a, 1), 1))); }},
      {"sliceSignature", [](const Array& a) { return Value(signature(arg(a, 0))); }},
      {"maskSignature", [](const Array& a) {
         auto get = [&](const char* key) { const Value* found = arg(a, 0).find(key); return found ? *found : kNull; };
         return Value(prism::json::serialize(Array{get("enabled"), get("invert"), get("mode"), get("points")}));
       }},
      {"buildSliceMesh", [](const Array& a) {
         const auto mesh = out::buildSliceMesh(slice(arg(a, 0)), num(arg(a, 1), "subdivisions", 8));
         return Value(Object{{"valid", mesh.valid}, {"positions", toJson(mesh.positions)}, {"uvs", toJson(mesh.uvs)}, {"locals", toJson(mesh.locals)},
                             {"indices", indices(mesh.indices)}, {"wideIndices", mesh.wideIndices}, {"matrix", toJson(mesh.matrix)},
                             {"vertexCount", static_cast<double>(mesh.vertexCount)}, {"signature", mesh.signature}});
       }},
      {"meshScreenPositions", [](const Array& a) {
         const Value& mesh = arg(a, 0);
         return toJson(out::meshScreenPositions(mesh.find("positions") ? numbers(*mesh.find("positions")) : std::vector<double>{}, matrix(mesh.find("matrix") ? *mesh.find("matrix") : kNull)));
       }},
      {"sliceOutputOutline", [](const Array& a) { return toJson(out::sliceOutputOutline(slice(arg(a, 0)), static_cast<int>(num(&arg(a, 1), 8)))); }},
      {"sliceInputOutline", [](const Array& a) { return toJson(out::sliceInputOutline(slice(arg(a, 0)))); }},
      // output-model.js
      {"outputConstants", [](const Array&) { return out::outputConstants(); }},
      {"uid", [](const Array& a) { return Value(out::uid(arg(a, 0).isString() ? arg(a, 0).asString() : "id")); }},
      {"identityWarpPoints", [](const Array& a) { return out::identityWarpPoints(static_cast<int>(num(&arg(a, 0))), static_cast<int>(num(&arg(a, 1)))); }},
      {"normalizeWarp", [](const Array& a) { return out::normalizeWarp(arg(a, 0)); }},
      {"normalizeOutputConfig", [](const Array& a) { return out::normalizeOutputConfig(arg(a, 0), arg(a, 1)); }},
      {"createSlice", [](const Array& a) { return out::createSlice(arg(a, 0), arg(a, 1)); }},
      {"createPolygonSlice", [](const Array& a) { return out::createPolygonSlice(arg(a, 0), arg(a, 1)); }},
      {"shapePoints", [](const Array& a) { return out::shapePoints(arg(a, 0), arg(a, 1)); }},
      {"createMask", [](const Array& a) { return out::createMask(arg(a, 0), arg(a, 1)); }},
      {"createScreen", [](const Array& a) { return out::createScreen(arg(a, 0), arg(a, 1)); }},
      {"screenFromComposition", [](const Array& a) { return out::screenFromComposition(arg(a, 0), arg(a, 1)); }},
      {"createOutputConfig", [](const Array& a) { return out::createOutputConfig(arg(a, 0)); }},
      {"duplicateSlice", [](const Array& a) { return out::duplicateSlice(arg(a, 0), arg(a, 1)); }},
      {"rectCorners", [](const Array& a) { return out::rectCorners(arg(a, 0)); }},
      {"boundsOf", [](const Array& a) { return out::boundsOf(arg(a, 0)); }},
      // model.js (the data half) and the registry it reads
      {"modelInit", [](const Array& a) {
         if (!lg::Registry::instance().loaded()) lg::Registry::instance().load(arg(a, 0).isString() ? arg(a, 0).asString() : "");
         Object constants = lg::modelConstants().asObject();
         Array blends, transitions;
         for (const auto& id : lg::Registry::instance().blendIds()) blends.push_back(id);
         for (const auto& id : lg::Registry::instance().transitionIds()) transitions.push_back(id);
         constants["BLEND_IDS"] = blends;
         constants["TRANSITION_IDS"] = transitions;
         return Value(constants);
       }},
      // animation.js, automation.js, dashboard.js
      {"foldPhase", [](const Array& a) { const auto f = lg::foldPhase(arg(a, 0), jsNumber(&arg(a, 1))); return Value(Object{{"phase", f.phase}, {"cycle", f.cycle}}); }},
      {"shapeValue", [](const Array& a) { return Value(lg::shapeValue(arg(a, 0), jsNumber(&arg(a, 1)), arg(a, 2).isNull() ? 0 : jsNumber(&arg(a, 2)))); }},
      {"outputValue", [](const Array& a) { return lg::outputValue(arg(a, 0), jsNumber(&arg(a, 1))); }},
      {"bandLevel", [](const Array& a) {
         if (!arg(a, 0).isArray() || arg(a, 0).asArray().empty()) return Value(0);
         const auto spectrum = numberList(arg(a, 0));
         return Value(lg::bandLevel(&spectrum, jsNumber(&arg(a, 1)), jsNumber(&arg(a, 2))));
       }},
      {"createAnimation", [](const Array& a) { return lg::createAnimation(&arg(a, 0), &arg(a, 1)); }},
      {"normalizeAnimation", [](const Array& a) { return lg::normalizeAnimation(arg(a, 0), arg(a, 1).isObject() ? arg(a, 1) : Value(Object{})); }},
      {"normalizeAnimationsWith", [](const Array& a) {
         // (input, { key: param }) with the params already looked up by the caller.
         static const std::regex pattern("^[a-zA-Z0-9_.:-]{1,80}$");
         Object out;
         if (!arg(a, 0).isObject()) return Value(out);
         const Value& params = arg(a, 1);
         for (const auto& [key, value] : arg(a, 0).asObject()) {
           if (!std::regex_match(key, pattern) || key == "__proto__" || key == "constructor" || key == "prototype") continue;
           const Value* p = params.isObject() ? params.find(key) : nullptr;
           Value animation = lg::normalizeAnimation(value, p && p->isObject() ? *p : Value(Object{}));
           if (!animation.isNull()) out[key] = animation;
         }
         return Value(out);
       }},
      {"animatorCreate", [](const Array&) { static int next = 0; animators()[++next] = std::make_unique<lg::Animator>(); return Value(next); }},
      {"animatorDispose", [](const Array& a) { animators().erase(static_cast<int>(jsNumber(&arg(a, 0)))); return Value(); }},
      {"animatorCall", [](const Array& a) {
         // (id, method, animationId, animation?, context?)
         const auto found = animators().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == animators().end()) throw out::ModelError("TypeError", "Unknown animator.");
         lg::Animator& animator = *found->second;
         const std::string method = arg(a, 1).isString() ? arg(a, 1).asString() : "";
         const int id = static_cast<int>(jsNumber(&arg(a, 2)));
         if (method == "reset") { animator.reset(id); return Value(); }
         if (method == "phase") return Value(animator.phase(id));
         if (method == "level") return Value(animator.level(id));
         const Value& c = arg(a, 4);
         lg::Animator::Context context;
         context.dt = jsNumber(c.isObject() ? c.find("dt") : nullptr);
         if (const Value* beat = c.isObject() ? c.find("beat") : nullptr; beat && beat->isNumber()) context.beat = beat->asNumber();
         if (const Value* position = c.isObject() ? c.find("clipPosition") : nullptr; position && position->isNumber()) context.clipPosition = position->asNumber();
         if (const Value* dial = c.isObject() ? c.find("dial") : nullptr) context.dial = *dial;
         std::vector<double> spectrum;
         if (const Value* s = c.isObject() ? c.find("spectrum") : nullptr; s && s->isArray()) { spectrum = numberList(*s); context.spectrum = &spectrum; }
         return animator.evaluate(id, arg(a, 3), context);
       }},
      {"animationSpectrumRequests", [](const Array& a) {
         Array list;
         for (const auto& [source, id] : lg::animationSpectrumRequests(arg(a, 0), arg(a, 1))) list.push_back(Array{source, id});
         return Value(list);
       }},
      {"applyAnimations", [](const Array& a) {
         // (project, frames, animatorId, { dt, beat }, { "<source>|<id>": spectrum })
         const auto found = animators().find(static_cast<int>(jsNumber(&arg(a, 2))));
         if (found == animators().end()) throw out::ModelError("TypeError", "Unknown animator.");
         Value project = prism::json::parse(prism::json::serialize(arg(a, 0)));
         lg::Spectra spectra;
         if (arg(a, 4).isObject()) for (const auto& [key, value] : arg(a, 4).asObject()) spectra.bands[key] = numberList(value);
         const Value& o = arg(a, 3);
         const Value* dt = o.isObject() ? o.find("dt") : nullptr;
         const Value* beat = o.isObject() ? o.find("beat") : nullptr;
         const int count = lg::applyAnimations(project, arg(a, 1), *found->second, dt ? jsNumber(dt) : 0, beat ? jsNumber(beat) : 0, spectra);
         return Value(Object{{"count", count}, {"project", project}});
       }},
      {"dashboardCall", [](const Array& a) {
         // (method, target, scope, ...): the changed target comes back with the result.
         const std::string method = arg(a, 0).isString() ? arg(a, 0).asString() : "";
         Value target = prism::json::parse(prism::json::serialize(arg(a, 1)));
         const std::string scope = arg(a, 2).isString() ? arg(a, 2).asString() : "";
         Value result;
         if (method == "assign") result = lg::assignDashboard(target, scope, arg(a, 3), arg(a, 4));
         else if (method == "move") result = lg::moveDashboard(target, scope, arg(a, 3), arg(a, 4));
         else if (method == "sync") lg::syncDashboard(target, scope, arg(a, 3));
         return Value(Object{{"result", result}, {"target", target}});
       }},
      {"compositionCall", [](const Array& a) {
         // (method, project, args...): the changed project comes back with the result.
         const std::string method = arg(a, 0).isString() ? arg(a, 0).asString() : "";
         Value project = prism::json::parse(prism::json::serialize(arg(a, 1)));
         auto p = [&](std::size_t i) -> const Value& { return arg(a, 2 + i); };
         auto opt = [&](std::size_t i) -> const Value* { return p(i).isNull() ? nullptr : &p(i); };
         Value result, clipboard;
         if (method == "columnCount") result = lg::columnCount(project);
         else if (method == "setColumnCount") result = lg::setColumnCount(project, p(0));
         else if (method == "insertColumn") result = lg::insertColumn(project, opt(0));
         else if (method == "removeColumn") result = lg::removeColumn(project, p(0));
         else if (method == "addDeck") result = lg::addDeck(project, opt(0), opt(1));
         else if (method == "removeDeck") result = lg::removeDeck(project, p(0));
         else if (method == "renameDeck") result = lg::renameDeck(project, p(0), opt(1));
         else if (method == "moveDeck") result = lg::moveDeck(project, p(0), p(1));
         else if (method == "addLayer") result = lg::addLayer(project, opt(0), opt(1));
         else if (method == "removeLayer") result = lg::removeLayer(project, p(0));
         else if (method == "moveLayer") result = lg::moveLayer(project, p(0), p(1));
         else if (method == "getSlot") result = lg::getSlot(project, p(0));
         else if (method == "findClipSlot") result = lg::findClipSlot(project, p(0));
         else if (method == "moveClip") result = lg::moveClip(project, p(0), p(1), !(p(2).isObject() && p(2).find("swap") && p(2).find("swap")->isBool() && !p(2).find("swap")->asBool()));
         else if (method == "copyClip") result = lg::copyClip(project, p(0), "copy");
         else if (method == "cutClip") result = lg::copyClip(project, p(0), "cut");
         else if (method == "pasteClip") { clipboard = p(1); clipboard = prism::json::parse(prism::json::serialize(clipboard)); result = lg::pasteClip(project, p(0), clipboard); }
         else if (method == "pruneGroups") lg::pruneGroups(project);
         else if (method == "setLayerGroup") result = lg::setLayerGroup(project, p(0), p(1));
         else if (method == "createGroupForLayer") result = lg::createGroupForLayer(project, p(0), opt(1));
         else if (method == "ungroup") lg::ungroup(project, p(0));
         else if (method == "duplicateLayer") result = lg::duplicateLayer(project, p(0));
         else if (method == "clearLayerClips") result = lg::clearLayerClips(project, p(0));
         else if (method == "persistentAt") result = lg::persistentAt(project, p(0), jsNumber(&p(1)));
         else if (method == "visibleSlot") result = lg::visibleSlot(project, p(0), p(1), jsNumber(&p(2)));
         else if (method == "visibleClips") result = lg::visibleClips(project, p(0), p(1));
         else if (method == "setPersistent") result = lg::setPersistent(project, p(0), jsTruthy(&p(1)));
         else if (method == "reconcilePersistent") lg::reconcilePersistent(project, opt(0));
         else throw out::ModelError("TypeError", "Unknown composition function " + method + ".");
         return Value(Object{{"result", result}, {"project", project}, {"clipboard", clipboard}});
       }},
      {"transportCreate", [](const Array&) { static int next = 0; transports()[++next] = std::make_unique<lg::Transport>(); return Value(next); }},
      {"transportDispose", [](const Array& a) { transports().erase(static_cast<int>(jsNumber(&arg(a, 0)))); return Value(); }},
      {"transportCall", [](const Array& a) {
         // (id, method, project, replaced, args...)
         const auto found = transports().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == transports().end()) throw out::ModelError("TypeError", "Unknown transport.");
         lg::Transport& transport = *found->second;
         const std::string method = arg(a, 1).isString() ? arg(a, 1).asString() : "";
         Value project = prism::json::parse(prism::json::serialize(arg(a, 2)));  // a private copy to change in place
         const auto before = mutableFields(project);
         transport.bind(project, truthy(&arg(a, 3)));
         auto p = [&](std::size_t i) -> const Value& { return arg(a, 4 + i); };
         auto text = [&](std::size_t i) { return p(i).isString() ? p(i).asString() : jsString(p(i)); };
         Value result;
         if (method == "tick") result = transport.tick(jsNumber(&p(0)));
         else if (method == "triggerRouted") result = transport.triggerRouted(text(0), text(1), jsNumber(&p(2)), p(3).isObject() ? p(3) : Value(Object{}));
         else if (method == "setGlobalDirection") {
           const std::string mode = p(0).isString() ? p(0).asString() : "";
           try { result = transport.setGlobalDirection(mode, truthy(p(1).isObject() ? p(1).find("pin") : nullptr)); }
           catch (const std::out_of_range& error) { throw out::ModelError("RangeError", error.what()); }
         }
         else if (method == "stop") result = transport.stop(text(0));
         else if (method == "release") {
           const Value* options = p(2).isObject() ? &p(2) : nullptr;
           const Value* inputId = options ? options->find("inputId") : nullptr;
           result = transport.release(text(0), text(1), inputId);
         }
         else if (method == "seek") result = transport.seek(text(0), p(1).isNumber() ? p(1).asNumber() : NAN);
         else if (method == "cue") result = transport.cue(text(0), p(1));
         else if (method == "setCue") result = transport.setCue(text(0), p(1));
         else if (method == "syncBeat") result = transport.syncBeat(p(0).isNumber() ? p(0).asNumber() : NAN, &p(1), jsNumber(&p(2)));
         else if (method == "setExternalRate") { if (p(1).isNumber()) transport.setExternalRate(text(0), p(1).asNumber()); else transport.setExternalRate(text(0), std::nullopt); }
         else if (method == "resync") transport.resync(jsNumber(&p(0)));
         else if (method == "getState") result = transport.getState(text(0));
         else throw out::ModelError("TypeError", "Unknown transport method " + method + ".");
         return Value(Object{{"result", result}, {"patches", patches(before, project)}, {"beat", transport.beat()}});
       }},
      {"createClip", [](const Array& a) { return lg::createClip(&arg(a, 0), &arg(a, 1)); }},
      {"createGroup", [](const Array& a) { return lg::createGroup(&arg(a, 0)); }},
      {"createLayer", [](const Array& a) { return lg::createLayer(&arg(a, 0)); }},
      {"createProject", [](const Array&) { return lg::createProject(); }},
      {"validateProject", [](const Array& a) { return lg::validateProject(arg(a, 0)); }},
      {"serializeProject", [](const Array& a) { return lg::serializeProject(arg(a, 0)); }},
      {"crossfadeGain", [](const Array& a) { return Value(lg::crossfadeGain(&arg(a, 0), &arg(a, 1), &arg(a, 2))); }},
      {"effectiveTriggerStyle", [](const Array& a) { return Value(lg::effectiveTriggerStyle(&arg(a, 0), &arg(a, 1))); }},
      {"normalizeDashboard", [](const Array& a) { return lg::normalizeDashboard(&arg(a, 0), arg(a, 1).isString() ? arg(a, 1).asString() : ""); }},
      // controls.js
      {"applyOSC", [](const Array& a) {
         Value project = prism::json::parse(prism::json::serialize(arg(a, 0)));
         Object out = lg::applyOSC(project, arg(a, 1), arg(a, 2)).asObject();
         out["project"] = project;
         return Value(out);
       }},
      // controllers/manager.js
      {"apcManager", [](const Array& a) {
         const std::string method = arg(a, 1).isString() ? arg(a, 1).asString() : "";
         if (method == "create") {
           static int next = 0;
           auto entry = std::make_unique<ManagerEntry>();
           entry->manager = std::make_unique<lg::ApcManager>(entry->host);
           entry->host.manager = entry->manager.get();
           managers()[++next] = std::move(entry);
           return Value(next);
         }
         const int id = static_cast<int>(jsNumber(&arg(a, 0)));
         const auto found = managers().find(id);
         if (found == managers().end()) throw std::out_of_range("Unknown controller manager.");
         if (method == "release") { managers().erase(found); return Value(); }
         ManagerEntry& entry = *found->second;
         lg::ApcManager& m = *entry.manager;
         entry.host.snapshot = arg(a, 3);
         entry.host.actions.clear(); entry.host.sends.clear(); entry.host.effects.clear(); entry.host.changed = 0;
         const Value& args = arg(a, 2);
         auto at = [&](std::size_t i) -> const Value& { return args.isArray() && i < args.asArray().size() ? args.asArray()[i] : kNull; };
         auto device = [&](const Value& key) { return key.isString() ? m.find(key.asString()) : nullptr; };
         Value result;
         if (method == "scan") m.scan(portList(at(0)), portList(at(1)));
         else if (method == "setEnabled") m.setEnabled(at(0).isString() ? at(0).asString() : "", jsTruthy(&at(1)));
         else if (method == "handle") result = m.handle(numberList(at(0)), at(1).isString() ? at(1).asString() : "");
         else if (method == "scroll") { if (auto* d = device(at(0))) m.scroll(*d, jsNumber(&at(1)), jsNumber(&at(2))); }
         else if (method == "view") { if (auto* d = device(at(0))) result = m.view(*d); }
         else if (method == "window") { if (auto* d = device(at(0))) result = m.window(*d); }
         else if (method == "sync") m.sync();
         else if (method == "blank") m.blank(at(0).isNull() ? nullptr : device(at(0)));
         else if (method == "status") result = m.status();
         else if (method == "undo") { if (at(0).isArray()) for (const Value& e : at(0).asArray()) m.undo(effectFrom(e)); }
         else throw std::domain_error("Unknown controller manager method " + method + ".");
         Array devices;
         for (const auto& d : m.devices())
           devices.push_back(Object{{"key", d->key}, {"name", d->name}, {"model", d->model.id}, {"inputUid", d->inputUid}, {"outputUid", d->outputUid},
                                    {"rowOffset", d->rowOffset}, {"columnOffset", d->columnOffset}, {"shift", d->shift}, {"deviceLayer", d->deviceLayer},
                                    {"ready", d->ready}, {"hostMode", d->hostMode}, {"deviceId", d->deviceId}});
         return Value(Object{{"result", result}, {"actions", entry.host.actions}, {"sends", entry.host.sends}, {"effects", entry.host.effects},
                             {"changed", entry.host.changed}, {"devices", devices}});
       }},
      // controllers/apc.js
      {"apcConstants", [](const Array&) { return lg::apcConstants(); }},
      {"apcMatchModel", [](const Array& a) {
         const lg::ApcModel* model = lg::matchApcModel(arg(a, 0).isString() ? arg(a, 0).asString() : "");
         return model ? Value(model->id) : Value();
       }},
      {"apcIdentityDeviceId", [](const Array& a) { return lg::apcIdentityDeviceId(lg::apcModelFrom(arg(a, 0)), numberList(arg(a, 1))); }},
      {"apcIntroduction", [](const Array& a) {
         Array out;
         for (double byte : lg::apcIntroduction(lg::apcModelFrom(arg(a, 0)), jsNumber(&arg(a, 1)), jsNumber(&arg(a, 2)))) out.push_back(byte);
         return Value(out);
       }},
      {"apcDecode", [](const Array& a) { return lg::apcDecode(numberList(arg(a, 0)), lg::apcModelFrom(arg(a, 1))); }},
      {"apcLedFrame", [](const Array& a) {
         Array out;
         for (const auto& [key, m] : lg::apcLedFrame(lg::apcModelFrom(arg(a, 0)), arg(a, 1))) out.push_back(Array{key, Array{m[0], m[1], m[2]}});
         return Value(out);
       }},
      {"apcRingSetup", [](const Array& a) {
         Array out;
         for (const auto& m : lg::apcRingSetup(lg::apcModelFrom(arg(a, 0)))) out.push_back(Array{m[0], m[1], m[2]});
         return Value(out);
       }},
      // reference/node/osc.cjs (OSC packets)
      {"parseOSC", [](const Array&) { return lg::parseOSC(gBinary.data, gBinary.length); }},
      {"encodeOSC", [](const Array& a) {
         const auto bytes = lg::encodeOSC(arg(a, 0), arg(a, 1));
         Array out;
         for (const auto byte : bytes) out.push_back(static_cast<double>(byte));
         return Value(out);
       }},
      // reference/node/prolink.cjs (packets)
      {"parseAnnounce", [](const Array&) { return lg::parseAnnounce(gBinary.data, gBinary.length); }},
      {"parseBeat", [](const Array&) { return lg::parseBeat(gBinary.data, gBinary.length); }},
      {"parseStatus", [](const Array&) { return lg::parseStatus(gBinary.data, gBinary.length); }},
      {"makeAnnounce", [](const Array& a) {
         const Value& o = arg(a, 0);
         std::vector<int> mac;
         if (const Value* m = o.find("mac"); m && m->isArray()) for (const Value& v : m->asArray()) mac.push_back(static_cast<int>(jsNumber(&v)));
         const Value* name = o.find("name");
         const Value* ip = o.find("ip");
         return bytesJson(lg::makeAnnounce(static_cast<int>(jsNumber(o.find("number"))), name ? jsString(*name) : "undefined", mac, ip && ip->isString() ? ip->asString() : ""));
       }},
      {"interfaceFor", [](const Array& a) { return lg::interfaceFor(&arg(a, 0), arg(a, 1)); }},
      {"dbMessage", [](const Array& a) {
         std::vector<std::uint32_t> args;
         if (arg(a, 2).isArray()) for (const Value& v : arg(a, 2).asArray()) args.push_back(static_cast<std::uint32_t>(static_cast<std::int64_t>(jsNumber(&v)) & 0xffffffff));
         return bytesJson(lg::dbMessage(static_cast<std::uint32_t>(static_cast<std::int64_t>(jsNumber(&arg(a, 0))) & 0xffffffff), static_cast<std::uint32_t>(jsNumber(&arg(a, 1))), args));
       }},
      {"decodeDbMessage", [](const Array&) {
         try {
           const auto decoded = lg::decodeDbMessage(gBinary.data, gBinary.length);
           return decoded ? Value(Object{{"message", decoded->message}, {"consumed", static_cast<double>(decoded->consumed)}}) : Value();
         } catch (const std::runtime_error& error) {
           throw out::ModelError("Error", error.what());
         }
       }},
      {"trackFromItems", [](const Array& a) { return lg::trackFromItems(jsNumber(&arg(a, 0)), arg(a, 1)); }},
      // smpte.js
      {"frameRate", [](const Array& a) { return Value(lg::frameRate(jsNumber(&arg(a, 0)), jsTruthy(&arg(a, 1)))); }},
      {"timecodeToFrames", [](const Array& a) { return Value(static_cast<double>(lg::timecodeToFrames(looseTimecode(arg(a, 0))))); }},
      {"framesToTimecode", [](const Array& a) { return keepFalsyDrop(timecodeJson(lg::framesToTimecode(jsNumber(&arg(a, 0)), jsNumber(&arg(a, 1)), jsTruthy(&arg(a, 2)))), arg(a, 2)); }},
      {"timecodeToSeconds", [](const Array& a) { return Value(lg::timecodeToSeconds(looseTimecode(arg(a, 0)))); }},
      {"secondsToTimecode", [](const Array& a) { return keepFalsyDrop(timecodeJson(lg::secondsToTimecode(jsNumber(&arg(a, 0)), jsNumber(&arg(a, 1)), jsTruthy(&arg(a, 2)))), arg(a, 2)); }},
      {"parseTimecode", [](const Array& a) {
         const auto tc = lg::parseTimecode(jsString(arg(a, 0)), jsNumber(&arg(a, 1)), jsTruthy(&arg(a, 2)));
         return tc ? timecodeJson(*tc) : Value();
       }},
      {"formatTimecode", [](const Array& a) {
         const Value& v = arg(a, 0);
         if (v.isNumber() || (v.isObject() && v.find("$number"))) return Value(lg::formatTimecode(lg::secondsToTimecode(jsNumber(&v), jsNumber(&arg(a, 1)), jsTruthy(&arg(a, 2)))));
         return Value(lg::formatTimecode(looseTimecode(v)));
       }},
      {"ltcBits", [](const Array& a) {
         const auto bits = lg::ltcBits(looseTimecode(arg(a, 0)), jsNumber(arg(a, 1), "userBits"));
         Array list;
         for (auto b : bits) list.push_back(static_cast<double>(b));
         return Value(list);
       }},
      {"generateLTC", [](const Array& a) {
         // toTimecode(start, fps, dropFrame), then the samples as a binary result.
         const Value& o = arg(a, 0);
         auto get = [&](const char* key) { return o.isObject() ? o.find(key) : nullptr; };
         const Value* startValue = get("start");
         const double fps = get("fps") ? jsNumber(get("fps")) : 25;
         const bool drop = jsTruthy(get("dropFrame"));
         lg::Timecode start;
         if (!startValue || startValue->isNumber() || (startValue->isObject() && startValue->find("$number"))) start = lg::secondsToTimecode(startValue ? jsNumber(startValue) : 0, fps, drop);
         else if (startValue->isString()) { const auto parsed = lg::parseTimecode(startValue->asString(), fps, drop); start = parsed ? *parsed : lg::secondsToTimecode(0, fps, drop); }
         else {
           // normalize({ fps, dropFrame, ...value })
           const Value fpsValue(fps), dropValue(drop);
           start = looseTimecode(startValue->isNull() ? Value(Object{}) : *startValue, &fpsValue, &dropValue);
         }
         const std::vector<float> samples = lg::generateLTC(start, get("frames") ? jsNumber(get("frames")) : 1, get("sampleRate") ? jsNumber(get("sampleRate")) : 48000,
                                                            get("amplitude") ? jsNumber(get("amplitude")) : 0.5, get("userBits") ? jsNumber(get("userBits")) : 0);
         gOutBinary.assign(reinterpret_cast<const std::uint8_t*>(samples.data()), reinterpret_cast<const std::uint8_t*>(samples.data()) + samples.size() * sizeof(float));
         return Value(Object{{"float32", static_cast<double>(samples.size())}});
       }},
      {"clipTimeFromTimecode", [](const Array& a) {
         const Value& o = arg(a, 0);
         auto get = [&](const char* key, double fallback) { const Value* v = o.isObject() ? o.find(key) : nullptr; return v ? jsNumber(v) : fallback; };
         const Value* mode = o.isObject() ? o.find("mode") : nullptr;
         const Value* time = o.isObject() ? o.find("timecodeSeconds") : nullptr;
         const Value* duration = o.isObject() ? o.find("clipDuration") : nullptr;
         const auto result = lg::clipTimeFromTimecode(time ? jsNumber(time) : NAN, get("clipOffsetSeconds", 0), duration ? jsNumber(duration) : NAN, get("inPoint", 0), get("outPoint", 1),
                                                      mode && mode->isString() ? mode->asString() : "hold");
         return result ? Value(*result) : Value();
       }},
      // track-triggers.js
      {"normalizeTrackTriggers", [](const Array& a) { return lg::normalizeTrackTriggers(arg(a, 0)); }},
      {"triggerMatches", [](const Array& a) { return Value(lg::triggerMatches(arg(a, 0), arg(a, 1))); }},
      {"playerFor", [](const Array& a) {
         const auto chosen = lg::playerFor(arg(a, 0), arg(a, 1), truthy(arg(a, 2).isObject() ? arg(a, 2).find("requireOnAir") : nullptr));
         return chosen ? Value(Object{{"index", static_cast<double>(chosen->first)}, {"live", chosen->second}}) : Value();
       }},
      {"clipPosition", [](const Array& a) { return Value(lg::clipPosition(arg(a, 0), arg(a, 1), arg(a, 2), jsNumber(&arg(a, 3)))); }},
      {"trackLabel", [](const Array& a) { return Value(lg::trackLabel(arg(a, 0))); }},
      // reference/ltc-worklet.js (PrismLTCDecoder) and the TimecodeInput clock
      {"ltcDecoderCreate", [](const Array& a) {
         static int next = 0;
         decoders()[++next] = std::make_unique<lg::LtcDecoder>(jsNumber(&arg(a, 0)), arg(a, 1).isNull() ? 0.2 : jsNumber(&arg(a, 1)));
         return Value(Object{{"id", next}, {"sampleRate", decoders()[next]->sampleRate()}});
       }},
      {"ltcDecoderDispose", [](const Array& a) { decoders().erase(static_cast<int>(jsNumber(&arg(a, 0)))); return Value(); }},
      {"ltcDecoderCall", [](const Array& a) {
         // (id, "process" | "reset" | "checkLoss", startSample) with Float32 samples as the binary argument.
         const auto found = decoders().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == decoders().end()) throw out::ModelError("TypeError", "Unknown LTC decoder.");
         lg::LtcDecoder& decoder = *found->second;
         Array frames;
         double losses = 0;
         decoder.onFrame = [&](const lg::LtcFrame& f) { frames.push_back(ltcFrameJson(f)); };
         decoder.onLoss = [&] { losses++; };
         const std::string what = arg(a, 1).isString() ? arg(a, 1).asString() : "";
         if (what == "reset") decoder.reset();
         else if (what == "checkLoss") decoder.checkLoss(jsNumber(&arg(a, 2)));
         else {
           const double start = jsNumber(&arg(a, 2));
           decoder.process(reinterpret_cast<const float*>(gBinary.data), gBinary.data ? gBinary.length / sizeof(float) : 0, std::isfinite(start) ? start : 0);
         }
         decoder.onFrame = nullptr;
         decoder.onLoss = nullptr;
         return Value(Object{{"frames", frames}, {"losses", losses}, {"errors", static_cast<double>(decoder.errors())}});
       }},
      {"timecodeClockCreate", [](const Array&) { static int next = 0; clocks()[++next] = std::make_unique<lg::TimecodeClock>(); return Value(next); }},
      {"timecodeClockDispose", [](const Array& a) { clocks().erase(static_cast<int>(jsNumber(&arg(a, 0)))); return Value(); }},
      {"timecodeClockCall", [](const Array& a) {
         // (id, "message" | "state" | "stop", settings, now, data?, sampleRate?)
         const auto found = clocks().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == clocks().end()) throw out::ModelError("TypeError", "Unknown timecode clock.");
         lg::TimecodeClock& clock = *found->second;
         clockSettings(clock, arg(a, 2));
         const double now = jsNumber(&arg(a, 3));
         const std::string what = arg(a, 1).isString() ? arg(a, 1).asString() : "";
         if (what == "state") {
           lg::TimecodeClock::Snapshot snapshot;
           const auto events = clock.state(now, snapshot);
           return Value(Object{{"events", eventsJson(events)}, {"state", snapshotJson(snapshot)}});
         }
         if (what == "stop") return Value(Object{{"events", eventsJson(clock.stop(now))}});
         const Value& data = arg(a, 4);
         if (!data.isObject()) return Value(Object{{"events", Array{}}});
         const Value* signal = data.find("signal");
         const bool lost = signal && signal->isBool() && !signal->asBool();
         auto strict = [&](const char* key) { const Value* v = data.find(key); return v && v->isNumber() ? v->asNumber() : NAN; };  // Number.isFinite: no coercion
         const std::array<double, 5> fields{strict("hours"), strict("minutes"), strict("seconds"), strict("frames"), strict("sampleTime")};
         const Value* fps = data.find("fps");
         const auto events = clock.message(lost, fields, fps && fps->isNumber() ? fps->asNumber() : NAN, truthy(data.find("dropFrame")), jsNumber(data.find("userBits")),
                                           truthy(data.find("reverse")), jsNumber(&arg(a, 5)), now);
         return Value(Object{{"events", eventsJson(events)}});
       }},
      // reference/node/dmx-network.cjs (codec)
      {"portAddress", [](const Array& a) { return Value(out::portAddress(num(&arg(a, 0)), num(&arg(a, 1)), num(&arg(a, 2)))); }},
      {"encodeArtDmx", [](const Array& a) {
         const Value& o = arg(a, 0);
         const double universe = field(o, "universe", 0), sequence = field(o, "sequence", 0), physical = field(o, "physical", 0);
         const auto data = byteList(o.find("data"));
         if (!data) { out::encodeArtDmx(universe, sequence, physical, {}); throw std::domain_error("DMX data must be a Uint8Array of at most 512 bytes."); }
         return bytesJson(out::encodeArtDmx(universe, sequence, physical, *data));
       }},
      {"encodeArtPoll", [](const Array& a) { return bytesJson(out::encodeArtPoll(field(arg(a, 0), "flags", 0), field(arg(a, 0), "diagPriority", 0x10))); }},
      {"encodeArtPollReply", [](const Array& a) {
         const Value& o = arg(a, 0);
         out::PollReply r;
         r.ip = textField(o, "ip", "0.0.0.0");
         r.port = field(o, "port", out::kArtnetPort);
         r.version = field(o, "version", 1);
         r.shortName = textField(o, "shortName", "PrismVJ");
         r.longName = textField(o, "longName", "PrismVJ");
         r.nodeReport = textField(o, "nodeReport", "");
         r.oem = field(o, "oem", 0xffff);
         r.estaMan = field(o, "estaMan", 0);
         r.bindIndex = field(o, "bindIndex", 0);
         r.style = field(o, "style", 0);
         const Value* ports = o.find("ports");
         if (ports && !ports->isNull()) {
           if (!ports->isArray()) throw std::out_of_range("Invalid ArtPollReply fields.");
           for (const Value& entry : ports->asArray()) {
             const Value* direction = entry.find("direction");
             r.ports.push_back({direction && direction->isString() ? direction->asString() : "", num(entry.find("universe"))});
           }
         }
         if (const auto mac = byteList(o.find("mac")); mac && mac->size() == 6) { std::array<std::uint8_t, 6> m{}; std::copy(mac->begin(), mac->end(), m.begin()); r.mac = m; }
         return bytesJson(out::encodeArtPollReply(r));
       }},
      // ui/shortcuts.js keyboard matching
      {"shortcutCreate", [](const Array&) { static int next = 0; shortcutEngines()[++next] = std::make_unique<lg::ShortcutEngine>(); return Value(next); }},
      {"shortcutKey", [](const Array& a) {
         auto found = shortcutEngines().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == shortcutEngines().end()) throw std::out_of_range("Unknown shortcut engine.");
         Value project = prism::json::parse(prism::json::serialize(arg(a, 1)));
         const Value& k = arg(a, 2);
         auto s = [&](const char* key) { const Value* v = k.find(key); return v && v->isString() ? v->asString() : std::string(); };
         auto b = [&](const char* key) { return jsTruthy(k.find(key)); };
         const Value& sel = arg(a, 3);
         lg::ShortcutSelection selection{sel.find("layerId") && sel.find("layerId")->isString() ? sel.find("layerId")->asString() : "",
                                         sel.find("clipId") && sel.find("clipId")->isString() ? sel.find("clipId")->asString() : "", ""};
         const auto outcome = found->second->handleKey(project, s("code"), b("shiftKey"), b("ctrlKey"), b("altKey"), b("down"), b("repeat"), selection, "t");
         Array writes, actions;
         for (const auto& w : outcome.writes) writes.push_back(Object{{"path", w.patchPath}, {"value", w.value}});
         for (const auto& act : outcome.actions) actions.push_back(Array{act.path, act.pressed, act.inputId});
         return Value(Object{{"project", project}, {"handled", outcome.handled}, {"writes", writes}, {"actions", actions}});
       }},
      {"describeKey", [](const Array& a) { return Value(lg::describeKey(arg(a, 0))); }},
      {"parseISF", [](const Array& a) {
         prism::logic::isf::Options options;
         const Value& o = arg(a, 1);
         const auto s = [&](const char* key) { const Value* v = o.isObject() ? o.find(key) : nullptr; return v && v->isString() ? v->asString() : std::string(); };
         options.fileName = s("fileName"); options.vertex = s("vertex"); options.id = s("id"); options.link = s("link"); options.author = s("author");
         if (const Value* assets = o.isObject() ? o.find("assets") : nullptr) options.assets = *assets;
         return prism::logic::isf::parse(arg(a, 0).asString(), options);
       }},
      {"isfSizeExpression", [](const Array& a) {
         std::vector<std::string> names;
         if (arg(a, 1).isArray()) for (const Value& v : arg(a, 1).asArray()) if (v.isString()) names.push_back(v.asString());
         return prism::logic::isf::parseSizeExpression(arg(a, 0), names);
       }},
      {"isfKind", [](const Array& a) { return Value(prism::logic::isf::kindOf(arg(a, 0))); }},
      {"isfCatalogEntry", [](const Array& a) { return prism::logic::isf::catalogEntry(arg(a, 0)); }},
      {"hapNormalizeSettings", [](const Array& a) { return prism::logic::hap::normalizeSettings(arg(a, 0)); }},
      {"hapResolveFormat", [](const Array& a) { return Value(prism::logic::hap::resolveFormat(arg(a, 0).isString() ? arg(a, 0).asString() : "", arg(a, 1).isString() ? arg(a, 1).asString() : "")); }},
      {"hapFilterChain", [](const Array& a) { return Value(prism::logic::hap::filterChain(jsNumber(&arg(a, 0)), jsNumber(&arg(a, 1)), arg(a, 2), arg(a, 3).isBool() && arg(a, 3).asBool())); }},
      {"hapOutputSize", [](const Array& a) { const auto [w, h] = prism::logic::hap::outputSize(jsNumber(&arg(a, 0)), jsNumber(&arg(a, 1)), arg(a, 2)); return Value(Object{{"width", w}, {"height", h}}); }},
      {"hapEncodeArgs", [](const Array& a) {
         Array out;
         for (auto& s : prism::logic::hap::encodeArgs(arg(a, 0).asString(), jsNumber(&arg(a, 1)), jsNumber(&arg(a, 2)), arg(a, 3).isBool() && arg(a, 3).asBool(), arg(a, 4), arg(a, 5).asString(), arg(a, 6).asString())) out.push_back(s);
         return Value(out);
       }},
      {"hapProbeItem", [](const Array& a) { return prism::logic::hap::probeItem(arg(a, 0)); }},
      {"hapParseRate", [](const Array& a) { return Value(prism::logic::hap::parseRate(arg(a, 0).isString() ? arg(a, 0).asString() : "")); }},
      {"hapProgress", [](const Array& a) { const auto s = prism::logic::hap::progressSeconds(arg(a, 0).asString()); return s ? Value(*s) : Value(); }},
      {"shortcutOsc", [](const Array& a) {
         auto found = shortcutEngines().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == shortcutEngines().end()) throw std::out_of_range("Unknown shortcut engine.");
         Value project = prism::json::parse(prism::json::serialize(arg(a, 1)));
         const auto outcome = found->second->handleOsc(project, arg(a, 2).isString() ? arg(a, 2).asString() : "", arg(a, 3), lg::ShortcutSelection{});
         Array actions;
         for (const auto& act : outcome.actions) actions.push_back(Array{act.path, act.pressed});
         return Value(Object{{"project", project}, {"handled", outcome.handled}, {"actions", actions}});
       }},
      {"shortcutMidi", [](const Array& a) {
         auto found = shortcutEngines().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == shortcutEngines().end()) throw std::out_of_range("Unknown shortcut engine.");
         Value project = prism::json::parse(prism::json::serialize(arg(a, 1)));
         std::vector<std::uint8_t> data;
         if (arg(a, 2).isArray()) for (const Value& b : arg(a, 2).asArray()) data.push_back(static_cast<std::uint8_t>(jsNumber(&b)));
         const auto outcome = found->second->handleMidi(project, data, arg(a, 3).isString() ? arg(a, 3).asString() : "", lg::ShortcutSelection{});
         Array actions;
         for (const auto& act : outcome.actions) actions.push_back(Array{act.path, act.pressed, act.inputId});
         return Value(Object{{"project", project}, {"handled", outcome.handled}, {"actions", actions}});
       }},
      {"shortcutFeedback", [](const Array& a) {
         auto found = shortcutEngines().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == shortcutEngines().end()) throw std::out_of_range("Unknown shortcut engine.");
         Value project = prism::json::parse(prism::json::serialize(arg(a, 1)));
         Array out;
         for (const auto& message : found->second->feedback(project, lg::ShortcutSelection{})) {
           Array bytes;
           for (std::uint8_t b : message.bytes) bytes.push_back(static_cast<double>(b));
           out.push_back(Object{{"device", message.device}, {"bytes", bytes}});
         }
         return Value(out);
       }},
      {"midiClock", [](const Array& a) {
         lg::MidiClock clock;
         clock.enabled = true;
         Array out;
         if (arg(a, 0).isArray())
           for (const Value& tick : arg(a, 0).asArray()) {
             bool started = false;
             const auto bpm = clock.handle(static_cast<std::uint8_t>(jsNumber(&tick.asArray()[0])), jsNumber(&tick.asArray()[1]), &started);
             out.push_back(bpm ? Value(*bpm) : started ? Value("start") : Value());
           }
         return Value(out);
       }},
      {"describeMidi", [](const Array& a) { return Value(lg::describeMidi(arg(a, 0))); }},
      {"shortcutDmx", [](const Array& a) {
         auto found = shortcutEngines().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == shortcutEngines().end()) throw std::out_of_range("Unknown shortcut engine.");
         Value project = prism::json::parse(prism::json::serialize(arg(a, 1)));
         std::vector<std::uint8_t> data;
         if (arg(a, 3).isArray()) for (const Value& b : arg(a, 3).asArray()) data.push_back(static_cast<std::uint8_t>(jsNumber(&b)));
         const auto outcome = found->second->handleDmx(project, static_cast<int>(jsNumber(&arg(a, 2))), data, lg::ShortcutSelection{});
         Array actions;
         for (const auto& act : outcome.actions) actions.push_back(Array{act.path, act.pressed});
         return Value(Object{{"project", project}, {"handled", outcome.handled}, {"actions", actions}});
       }},
      // reference/node/prolink.cjs ProLink (client logic) and queryTrack
      {"prolinkState", [](const Array& a) {
         const std::string method = arg(a, 1).isString() ? arg(a, 1).asString() : "";
         if (method == "create") {
           static int next = 0;
           prolinks()[++next] = std::make_unique<lg::ProLinkState>(arg(a, 2));
           return Value(next);
         }
         const auto found = prolinks().find(static_cast<int>(jsNumber(&arg(a, 0))));
         if (found == prolinks().end()) throw std::out_of_range("Unknown Pro DJ Link state.");
         lg::ProLinkState& s = *found->second;
         const Value& interfaces = arg(a, 4);
         auto fn = [&interfaces] { return interfaces; };
         const double now = jsNumber(&arg(a, 2));
         const std::size_t length = gBinary.data ? gBinary.length : 0;
         if (method == "release") { prolinks().erase(found); return Value(); }
         if (method == "tick") return prolinkEvents(s.tick(now, fn));
         if (method == "announce") return prolinkEvents(s.announce(gBinary.data, length, arg(a, 3).isString() ? arg(a, 3).asString() : "", now, fn));
         if (method == "status") return prolinkEvents(s.status(gBinary.data, length, now));
         if (method == "beat") return prolinkEvents(s.beat(gBinary.data, length, now));
         if (method == "lookupDone") return prolinkEvents(s.lookupDone(arg(a, 3).isString() ? arg(a, 3).asString() : "", arg(a, 4), arg(a, 5).isString() ? arg(a, 5).asString() : "", now));
         if (method == "snapshot") return s.snapshot(now);
         if (method == "running") { s.setRunning(jsTruthy(&arg(a, 3))); return Value(); }
         if (method == "sending") { s.setSending(jsTruthy(&arg(a, 3))); return Value(); }
         if (method == "reset") { s.reset(); return Value(); }
         throw std::domain_error("Unknown Pro DJ Link method " + method + ".");
       }},
      {"queryTrack", [](const Array& a) {
         const Value& o = arg(a, 0);
         return lg::queryTrack(o.find("host") && o.find("host")->isString() ? o.find("host")->asString() : "", static_cast<int>(jsNumber(o, "dbPort")),
                               static_cast<int>(jsNumber(o, "ourNumber")), static_cast<int>(jsNumber(o, "slot")), static_cast<int>(jsNumber(o, "trackType")),
                               jsNumber(o, "trackId"), o.find("timeout") ? static_cast<int>(jsNumber(o, "timeout")) : 4000);
       }},
      {"networkInterfaces", [](const Array&) { return lg::networkInterfaces(); }},
      // reference/node/dmx-network.cjs DmxReceiver (packet logic)
      {"dmxInputCreate", [](const Array& a) {
         static int next = 0;
         dmxInputs()[++next] = std::make_unique<out::DmxInput>(arg(a, 0));
         return Value(next);
       }},
      {"dmxInputReceive", [](const Array& a) {
         out::DmxInput& input = dmxInput(arg(a, 0));
         const auto r = input.receive(gBinary.data, gBinary.data ? gBinary.length : 0, arg(a, 1).isString() ? arg(a, 1).asString() : "", static_cast<int>(jsNumber(&arg(a, 2))), jsNumber(&arg(a, 3)));
         Value dmx;
         if (r.dmx) {
           Array data;
           for (const auto b : r.dmx->data) data.push_back(static_cast<double>(b));
           dmx = Object{{"universe", r.dmx->universe}, {"data", data}, {"length", static_cast<double>(r.dmx->length)}, {"source", r.dmx->source},
                        {"sequence", r.dmx->sequence}, {"priority", r.dmx->priority}, {"protocol", input.protocol()}};
         }
         Array replies, errors;
         for (const auto& reply : r.replies) replies.push_back(bytesJson(reply));
         for (const auto& error : r.errors) errors.push_back(error);
         const auto& s = input.stats();
         return Value(Object{{"dmx", dmx}, {"poll", r.poll}, {"replies", replies}, {"errors", errors},
                             {"stats", Object{{"received", double(s.received)}, {"rejected", double(s.rejected)}, {"ignored", double(s.ignored)}, {"emitted", double(s.emitted)}}}});
       }},
      {"dmxInputReset", [](const Array& a) { dmxInput(arg(a, 0)).reset(); return Value(); }},
      {"dmxInputRelease", [](const Array& a) { dmxInputs().erase(static_cast<int>(jsNumber(&arg(a, 0)))); return Value(); }},
      {"decodeArtNet", [](const Array&) {
         const auto p = out::decodeArtNet(gBinary.data, gBinary.length);
         if (!p) return Value();
         if (p->opcode == out::kOpDmx) return Value(Object{{"opcode", p->opcode}, {"universe", p->universe}, {"sequence", p->sequence}, {"physical", p->physical}, {"data", bytesJson(p->data)}});
         if (p->opcode == out::kOpPoll) return Value(Object{{"opcode", p->opcode}, {"flags", p->flags}, {"diagPriority", p->diagPriority}});
         Array ports;
         for (const auto& [direction, universe] : p->ports) ports.push_back(Object{{"direction", direction}, {"universe", universe}});
         return Value(Object{{"opcode", p->opcode}, {"ip", p->ip}, {"port", p->port}, {"version", p->version}, {"netSwitch", p->netSwitch}, {"subSwitch", p->subSwitch},
                             {"oem", p->oem}, {"status1", p->status1}, {"estaMan", p->estaMan}, {"shortName", p->shortName}, {"longName", p->longName},
                             {"nodeReport", p->nodeReport}, {"ports", ports}, {"style", p->style}, {"mac", p->mac}, {"bindIndex", p->bindIndex}});
       }},
      {"e131MulticastAddress", [](const Array& a) { return Value(out::e131MulticastAddress(num(&arg(a, 0)))); }},
      {"encodeE131", [](const Array& a) {
         const Value& o = arg(a, 0);
         out::E131 p;
         p.universe = field(o, "universe", NAN);
         p.sequence = field(o, "sequence", 0);
         p.priority = field(o, "priority", 100);
         p.options = field(o, "options", 0);
         p.syncAddress = field(o, "syncAddress", 0);
         p.startCode = field(o, "startCode", 0);
         p.sourceName = textField(o, "sourceName", "PrismVJ");
         const auto cid = byteList(o.find("cid")), data = byteList(o.find("data"));
         p.cid = cid.value_or(out::Bytes{});
         if (!cid) p.cid.clear();
         if (!data) {
           // Header checks first, then the CID, then the data, as in the original.
           p.data = {};
           out::encodeE131(p);
           throw std::domain_error("DMX data must be a Uint8Array of at most 512 bytes.");
         }
         p.data = *data;
         return bytesJson(out::encodeE131(p));
       }},
      {"decodeE131", [](const Array&) {
         const auto p = out::decodeE131(gBinary.data, gBinary.length);
         if (!p) return Value();
         return Value(Object{{"universe", p->universe}, {"sequence", p->sequence}, {"priority", p->priority}, {"syncAddress", p->syncAddress}, {"options", p->options},
                             {"preview", p->preview}, {"terminated", p->terminated}, {"sourceName", p->sourceName}, {"cid", bytesJson(p->cid)},
                             {"startCode", p->startCode}, {"data", bytesJson(p->data)}});
       }},
      // dmx.js
      {"dmxConstants", [](const Array&) { return out::dmxConstants(); }},
      {"normalizeDmxConfig", [](const Array& a) { return out::normalizeDmxConfig(arg(a, 0)); }},
      {"fixtureFootprint", [](const Array& a) { return Value(out::fixtureFootprint(arg(a, 0))); }},
      {"dmxUniverseRoutes", [](const Array& a) {
         Array routes;
         for (const auto& [universe, host] : out::dmxUniverseRoutes(arg(a, 0))) routes.push_back(Array{universe, host});
         return Value(routes);
       }},
      {"findChannelOverlaps", [](const Array& a) {
         Array pairs;
         for (const auto& [first, second] : out::findChannelOverlaps(arg(a, 0))) pairs.push_back(Array{first, second});
         return Value(pairs);
       }},
      {"fixtureSampleRect", [](const Array& a) {
         // Only positive integer sizes clamp, as in the original.
         auto size = [&](const char* key) { const Value* v = arg(a, 1).find(key); return v && isInteger(*v) && v->asNumber() > 0 ? static_cast<int>(v->asNumber()) : 0; };
         const auto rect = out::fixtureSampleRect(arg(a, 0), size("width"), size("height"));
         return rect ? Value(Object{{"x", (*rect)[0]}, {"y", (*rect)[1]}, {"width", (*rect)[2]}, {"height", (*rect)[3]}}) : Value();
       }},
      {"dmxSamplerCreate", [](const Array&) {
         static int next = 0;
         samplers()[++next] = std::make_unique<out::DmxSampler>();
         return Value(next);
       }},
      {"dmxSamplerDispose", [](const Array& a) { samplers().erase(static_cast<int>(num(&arg(a, 0), 0))); return Value(); }},
      {"dmxSamplerClear", [](const Array& a) {
         const auto found = samplers().find(static_cast<int>(num(&arg(a, 0), 0)));
         if (found != samplers().end()) found->second->clear();
         return Value();
       }},
      {"dmxSamplerSample", [](const Array& a) {
         // (id, width, height, config, configChanged, { flipY, region }) with the pixels as the binary argument.
         const auto found = samplers().find(static_cast<int>(num(&arg(a, 0), 0)));
         if (found == samplers().end()) throw out::ModelError("TypeError", "Unknown DMX sampler.");
         const Value &width = arg(a, 1), &height = arg(a, 2), &options = arg(a, 5);
         if (!isInteger(width) || !isInteger(height)) throw std::out_of_range("Invalid DMX sample frame size.");
         const Value* flipY = options.find("flipY");
         const Value* regionValue = options.find("region");
         std::optional<out::DmxRegion> region;
         if (regionValue && !regionValue->isNull()) {
           if (!regionValue->isObject()) throw std::out_of_range("Invalid DMX sample region.");
           region = out::DmxRegion{num(*regionValue, "x"), num(*regionValue, "y"), num(*regionValue, "width"), num(*regionValue, "height")};
         }
         const auto& universes = found->second->sample(gBinary.data, gBinary.length, static_cast<int>(width.asNumber()), static_cast<int>(height.asNumber()), arg(a, 3),
                                                       !arg(a, 4).isBool() || arg(a, 4).asBool(), !flipY || flipY->isNull() || truthy(flipY), region);
         Array list;
         for (const auto& [universe, bytes] : universes) {
           Array channels;
           for (std::uint8_t value : bytes) channels.push_back(static_cast<double>(value));
           list.push_back(Array{universe, channels});
         }
         return Value(Object{{"universes", list}, {"stats", samplerStats(*found->second)}});
       }},
      {"dmxInputToValue", [](const Array& a) {
         const Value& options = arg(a, 1);
         auto field = [&](const char* key, const Value& fallback) { const Value* v = options.find(key); return v && !v->isNull() ? *v : fallback; };
         const Value channel = arg(a, 0), offset = field("offset", Value(0));
         if (!gBinary.data || !isInteger(channel) || !isInteger(offset)) return Value();
         const Value fine = field("fine", Value(false)), invert = field("invert", Value(false));
         const auto value = out::dmxInputToValue(gBinary.data, gBinary.length, channel.asNumber(), truthy(&fine), truthy(&invert), offset.asNumber());
         return value ? Value(*value) : Value();
       }},
      {"dmxValueToIndex", [](const Array& a) {
         if (!arg(a, 0).isNumber() || !arg(a, 1).isNumber()) return Value();
         const auto index = out::dmxValueToIndex(arg(a, 0).asNumber(), arg(a, 1).asNumber());
         return index ? Value(*index) : Value();
       }},
      {"artnetPortAddress", [](const Array& a) {
         if (!arg(a, 0).isNumber() || !arg(a, 1).isNumber() || !arg(a, 2).isNumber()) return Value();
         const auto address = out::artnetPortAddress(arg(a, 0).asNumber(), arg(a, 1).asNumber(), arg(a, 2).asNumber());
         return address ? Value(*address) : Value();
       }},
      {"splitArtnetPortAddress", [](const Array& a) {
         const Value& address = arg(a, 0);
         if (!isInteger(address) || address.asNumber() < 0 || address.asNumber() > 32767) return Value();
         const int value = static_cast<int>(address.asNumber());
         return Value(Object{{"net", value >> 8}, {"subnet", value >> 4 & 15}, {"universe", value & 15}});
       }},
  };
  return table;
}

std::string stringArg(napi_env env, napi_value value) {
  std::size_t length = 0;
  napi_get_value_string_utf8(env, value, nullptr, 0, &length);
  std::string text(length, '\0');
  napi_get_value_string_utf8(env, value, text.data(), length + 1, &length);
  return text;
}

// call(name, argsJson) -> '{"result":...}' or '{"error":{"type","message"}}'.
napi_value Call(napi_env env, napi_callback_info info) {
  std::size_t argc = 3;
  napi_value argv[3];
  napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
  std::string reply;
  gBinary = {};
  gOutBinary.clear();
  if (argc >= 3) {
    bool typed = false;
    napi_is_typedarray(env, argv[2], &typed);
    if (typed) {
      napi_typedarray_type type;
      std::size_t length = 0, offset = 0;
      void* data = nullptr;
      napi_value buffer;
      napi_get_typedarray_info(env, argv[2], &type, &length, &data, &buffer, &offset);
      if (type == napi_uint8_array || type == napi_uint8_clamped_array) gBinary = {static_cast<const std::uint8_t*>(data), length};
    }
  }
  try {
    if (argc < 2) throw out::ModelError("TypeError", "call(name, argsJson) needs two arguments.");
    const std::string name = stringArg(env, argv[0]);
    const auto& table = functions();
    const auto found = table.find(name);
    if (found == table.end()) throw out::ModelError("TypeError", "The spec binding has no function " + name + ".");
    const Value args = prism::json::parse(stringArg(env, argv[1]));
    const Value result = found->second(args.isArray() ? args.asArray() : Array{});
    reply = prism::json::serialize(Object{{"result", result}});
  } catch (const lg::ModelError& error) {
    reply = prism::json::serialize(Object{{"error", Object{{"type", error.kind}, {"message", error.what()}}}});
  } catch (const out::ModelError& error) {
    reply = prism::json::serialize(Object{{"error", Object{{"type", error.kind}, {"message", error.what()}}}});
  } catch (const std::out_of_range& error) {
    reply = prism::json::serialize(Object{{"error", Object{{"type", "RangeError"}, {"message", error.what()}}}});
  } catch (const std::domain_error& error) {
    reply = prism::json::serialize(Object{{"error", Object{{"type", "TypeError"}, {"message", error.what()}}}});
  } catch (const std::exception& error) {
    reply = prism::json::serialize(Object{{"error", Object{{"type", "Error"}, {"message", error.what()}}}});
  }
  gBinary = {};
  napi_value out;
  napi_create_string_utf8(env, reply.data(), reply.size(), &out);
  if (!gOutBinary.empty()) {
    // [json, ArrayBuffer]: the binary result travels without JSON.
    void* data = nullptr;
    napi_value buffer, pair;
    napi_create_arraybuffer(env, gOutBinary.size(), &data, &buffer);
    std::memcpy(data, gOutBinary.data(), gOutBinary.size());
    gOutBinary.clear();
    napi_create_array_with_length(env, 2, &pair);
    napi_set_element(env, pair, 0, out);
    napi_set_element(env, pair, 1, buffer);
    return pair;
  }
  return out;
}

napi_value Names(napi_env env, napi_callback_info) {
  napi_value list;
  napi_create_array(env, &list);
  std::uint32_t index = 0;
  for (const auto& [name, function] : functions()) {
    (void)function;
    napi_value text;
    napi_create_string_utf8(env, name.data(), name.size(), &text);
    napi_set_element(env, list, index++, text);
  }
  return list;
}

napi_value Init(napi_env env, napi_value exports) {
  napi_property_descriptor properties[] = {
      {"call", nullptr, Call, nullptr, nullptr, nullptr, napi_default, nullptr},
      {"names", nullptr, Names, nullptr, nullptr, nullptr, napi_default, nullptr},
  };
  napi_define_properties(env, exports, 2, properties);
  return exports;
}

}  // namespace

NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)
