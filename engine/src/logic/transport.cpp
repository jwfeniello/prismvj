#include "logic/transport.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "logic/model.h"
#include "logic/registry.h"

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr double kEps = 1e-9;
const std::vector<std::string> kDirections{"forward", "backward", "pause", "random"};
const std::vector<std::string> kTargets{"own", "selected", "free"};
const std::vector<std::string> kAuto{"off", "next", "previous", "random"};
const std::vector<double> kBeatLoops{0, 0.25, 0.5, 1, 2, 4};
const std::vector<double> kBpmSpeeds{0, 0.125, 0.25, 0.5, 1, 2, 4, 8, 16};
constexpr double kInf = std::numeric_limits<double>::infinity();

const Value* get(const Value* v, const char* key) { return v && v->isObject() ? v->find(key) : nullptr; }
// The raw number (JavaScript arithmetic on validated projects); NaN otherwise.
double num(const Value* v) {
  if (!v) return NAN;
  if (v->isNumber()) return v->asNumber();
  if (v->isBool()) return v->asBool() ? 1 : 0;
  if (v->isNull()) return 0;
  return NAN;
}
double num(const Value* v, const char* key) { return num(get(v, key)); }
double number(const Value* v, double fallback, double min, double max) { return v && v->isNumber() && std::isfinite(v->asNumber()) ? std::min(max, std::max(min, v->asNumber())) : fallback; }
bool truthy(const Value* v) {
  if (!v || v->isNull()) return false;
  if (v->isBool()) return v->asBool();
  if (v->isNumber()) return v->asNumber() != 0 && !std::isnan(v->asNumber());
  if (v->isString()) return !v->asString().empty();
  return true;
}
bool truthy(const Value* v, const char* key) { return truthy(get(v, key)); }
std::string str(const Value* v) { return v && v->isString() ? v->asString() : ""; }
std::string str(const Value* v, const char* key) { return str(get(v, key)); }
bool isString(const Value* v, const char* key, const char* text) { const Value* f = get(v, key); return f && f->isString() && f->asString() == text; }
void set(Value* object, const std::string& key, Value value) { if (Object* o = object ? json::mutableObject(*object) : nullptr) (*o)[key] = std::move(value); }
bool contains(const std::vector<std::string>& list, const std::string& value) { return std::find(list.begin(), list.end(), value) != list.end(); }
std::string choice(const Value* v, const std::vector<std::string>& values, const std::string& fallback) { return v && v->isString() && contains(values, v->asString()) ? v->asString() : fallback; }
// JavaScript ===.
bool strictEqual(const Value& a, const Value& b) {
  if (a.isNumber() && b.isNumber()) return a.asNumber() == b.asNumber();
  if (a.isString() && b.isString()) return a.asString() == b.asString();
  if (a.isBool() && b.isBool()) return a.asBool() == b.asBool();
  if (a.isNull() && b.isNull()) return true;
  return false;
}
double jsMod(double value, double range) {
  const double result = std::fmod(std::fmod(value, range) + range, range);
  const double tolerance = 1e-10 * std::min(1.0, range);
  return result < tolerance || range - result < tolerance ? 0 : result;
}
// seedFor(): FNV-1a over UTF-16 code units.
std::uint32_t seedFor(const std::string& id) {
  std::uint32_t seed = 2166136261u;
  auto mix = [&](std::uint32_t unit) { seed = (seed ^ unit) * 16777619u; };
  for (std::size_t i = 0; i < id.size();) {
    const unsigned char c = static_cast<unsigned char>(id[i]);
    std::uint32_t cp = c;
    std::size_t n = 1;
    if (c >= 0xF0 && i + 3 < id.size()) { cp = (c & 7u) << 18 | (id[i + 1] & 0x3Fu) << 12 | (id[i + 2] & 0x3Fu) << 6 | (id[i + 3] & 0x3Fu); n = 4; }
    else if (c >= 0xE0 && i + 2 < id.size()) { cp = (c & 15u) << 12 | (id[i + 1] & 0x3Fu) << 6 | (id[i + 2] & 0x3Fu); n = 3; }
    else if (c >= 0xC0 && i + 1 < id.size()) { cp = (c & 31u) << 6 | (id[i + 1] & 0x3Fu); n = 2; }
    if (cp > 0xFFFF) { cp -= 0x10000; mix(0xD800 + (cp >> 10)); mix(0xDC00 + (cp & 0x3FF)); } else mix(cp);
    i += n;
  }
  return seed;
}
double randomAt(std::uint32_t seed, double step) {
  const auto s = static_cast<std::uint32_t>(static_cast<std::int64_t>(step + 1));
  std::uint32_t value = seed + s * 0x9e3779b9u;
  value = (value ^ (value >> 16)) * 0x21f0aaadu;
  value = (value ^ (value >> 15)) * 0x735a2d97u;
  return static_cast<double>(value ^ (value >> 15)) / 4294967296.0;
}
}  // namespace

Transport::Entry* Transport::entry(const std::string& layerId) {
  const auto found = entries_.find(layerId);
  return found != entries_.end() ? &found->second : nullptr;
}

void Transport::bind(Value& project, bool replaced) {
  project_ = &project;
  if (replaced) {
    entries_.clear();
    order_.clear();
    memory_.clear();
    lastTime_.reset();
    beat_ = 0;
  }
}

void Transport::sync() {
  Value* project = project_;
  Value* layersValue = const_cast<Value*>(get(project, "layers"));
  Array* layers = layersValue ? json::mutableArray(*layersValue) : nullptr;
  const Value* decks = get(project, "decks");
  std::map<std::string, Value*> layerById;
  clips_.clear();
  if (layers)
    for (Value& layer : *layers) {
      layerById[str(&layer, "id")] = &layer;
      Value* clipsValue = const_cast<Value*>(get(&layer, "clips"));
      if (!clipsValue || !decks || !decks->isArray()) continue;
      for (const Value& deck : decks->asArray()) {
        Value* row = const_cast<Value*>(get(clipsValue, str(&deck, "id").c_str()));
        Array* slots = row ? json::mutableArray(*row) : nullptr;
        if (!slots) continue;
        for (Value& clip : *slots) if (clip.isObject()) clips_[str(&clip, "id")] = {&clip, &layer};
      }
    }
  // Group master speed scales every layer in the group.
  std::map<std::string, double> groupSpeed;
  if (const Value* groups = get(project, "groups"); groups && groups->isArray())
    for (const Value& g : groups->asArray()) groupSpeed[str(&g, "id")] = number(get(&g, "speed"), 1, 0, 16);
  speeds_.clear();
  if (layers)
    for (Value& layer : *layers) {
      const Value* gid = get(&layer, "groupId");
      const auto found = gid && gid->isString() ? groupSpeed.find(gid->asString()) : groupSpeed.end();
      speeds_[str(&layer, "id")] = found != groupSpeed.end() ? found->second : 1;
    }
  // Rebind every held state to this call's project.
  auto bindClip = [&](const std::string& id) -> Value* { const auto found = clips_.find(id); return found != clips_.end() ? found->second.clip : nullptr; };
  for (auto& [id, e] : entries_) {
    if (e.current) e.current->clip = bindClip(e.current->clipId);
    if (e.outgoing) e.outgoing->clip = bindClip(e.outgoing->clipId);
    if (e.pending) e.pending->clip = bindClip(e.pending->clipId);
  }
  // Snapshot before reconciling so moved/swapped playing clips keep their playheads.
  struct Active { std::shared_ptr<State> state; std::string layerId; };
  std::vector<Active> activeStates;
  std::vector<std::pair<Pending, std::string>> pendingMoves;
  std::set<State*> adopted;
  for (const auto& id : order_) if (entries_[id].current) activeStates.push_back({entries_[id].current, entries_[id].layerId});
  if (layers)
    for (Value& layerValue : *layers) {
      Value* layer = &layerValue;
      const std::string layerId = str(layer, "id");
      if (!entries_.count(layerId)) { entries_[layerId] = Entry{}; entries_[layerId].layerId = layerId; order_.push_back(layerId); }
      Entry& e = entries_[layerId];
      e.layer = layer;
      e.layerId = layerId;
      if (e.current && !clips_.count(e.current->clipId)) {
        const std::string removed = e.current->clipId;
        remember(*e.current);
        e.current.reset();
        e.outgoing.reset();
        if (isString(layer, "activeClipId", removed.c_str())) set(layer, "activeClipId", Value());
      }
      if (e.outgoing && !clips_.count(e.outgoing->clipId)) e.outgoing.reset();
      if (e.pending) {
        const auto source = clips_.find(e.pending->clipId);
        if (source == clips_.end()) e.pending.reset();
        else if (e.pending->target == "own" && str(source->second.layer, "id") != layerId) {
          pendingMoves.emplace_back(*e.pending, str(source->second.layer, "id"));
          e.pending.reset();
        } else {
          e.pending->clip = source->second.clip;
          e.pending->sourceLayerId = str(source->second.layer, "id");
        }
      }
      const Value* activeValue = get(layer, "activeClipId");
      const bool activeTruthy = truthy(activeValue);
      const std::string active = str(activeValue);
      const bool differs = !(e.current && activeValue && activeValue->isString() && activeValue->asString() == e.current->clipId);
      if (differs && activeTruthy) {
        const auto source = activeValue->isString() ? clips_.find(active) : clips_.end();
        const Active* moved = nullptr;
        for (const Active& item : activeStates)
          if (item.state->clipId == active && item.layerId != layerId && !adopted.count(item.state.get())) {
            const auto other = layerById.find(item.layerId);
            const Value* otherActive = other != layerById.end() ? get(other->second, "activeClipId") : nullptr;
            if (!(otherActive && otherActive->isString() && otherActive->asString() == active)) { moved = &item; break; }
          }
        if (source != clips_.end() && moved) {
          if (e.current) remember(*e.current);
          adopted.insert(moved->state.get());
          e.current = moved->state;
          e.current->clip = source->second.clip;
          e.outgoing.reset();
          e.elapsed = 0;
          e.fade = 0;
        } else if (source != clips_.end()) {
          const std::string sourceLayer = str(source->second.layer, "id");
          Request r;
          r.sourceLayerId = sourceLayer;
          r.target = sourceLayer == layerId ? "own" : "selected";
          activate(e, source->second.clip, r);
        } else {
          set(layer, "activeClipId", Value());
          e.current.reset();
          e.outgoing.reset();
        }
      } else if (!activeTruthy && e.current) {
        remember(*e.current);
        e.current.reset();
        e.outgoing.reset();
      }
      for (auto* state : {e.current.get(), e.outgoing.get()})
        if (state) {
          const auto source = clips_.find(state->clipId);
          state->clip = source->second.clip;
          state->sourceLayerId = str(source->second.layer, "id");
          state->voiceId = layerId + ":" + state->clipId;
          state->layerId = layerId;
        }
    }
  for (auto& [pending, layerId] : pendingMoves) {
    Entry* destination = entry(layerId);
    if (destination && !destination->pending) {
      destination->pending = pending;
      destination->pending->sourceLayerId = layerId;
      destination->pending->voiceId = layerId + ":" + pending.clipId;
    }
  }
  for (auto it = order_.begin(); it != order_.end();) {
    if (!layerById.count(*it)) { entries_.erase(*it); it = order_.erase(it); } else ++it;
  }
  for (auto it = memory_.begin(); it != memory_.end();) it = clips_.count(it->first) ? std::next(it) : memory_.erase(it);
}

void Transport::remember(const State& state) { memory_[state.clipId] = {state.position, state.direction, state.randomPhase, state.travel}; }

void Transport::activate(Entry& e, Value* clip, const Request& request) {
  const Value* pin = get(project_, "directionPin");
  if (pin && pin->isString() && contains(kDirections, pin->asString())) applyDirection(*clip, pin->asString());
  std::shared_ptr<State> previous = e.current;
  if (previous) remember(*previous);
  const std::string clipId = str(clip, "id");
  const Memory* saved = nullptr;
  if (isString(clip, "trigger", "continue") && !truthy(clip, "beatSync")) {
    const auto found = memory_.find(clipId);
    if (found != memory_.end()) saved = &found->second;
  }
  std::optional<double> relative;
  if (isString(clip, "trigger", "relative") && previous && previous->clipId != clipId && previous->clip) {
    const double in = num(previous->clip, "inPoint"), out = num(previous->clip, "outPoint");
    relative = std::min(1.0, std::max(0.0, (previous->position - in) / std::max(kEps, out - in)));
  }
  e.outgoing = previous && previous->clipId != clipId && num(e.layer, "transition") > 0 ? previous : nullptr;
  e.elapsed = 0;
  e.fade = number(get(e.layer, "transition"), 0, 0, 60);
  const auto& transitions = Registry::instance().transitionIds();
  if (isString(e.layer, "transitionMode", "random")) {
    const double index = std::floor(randomAt(seedFor(clipId), ++e.transitionSequence) * transitions.size());
    e.transitionMode = index >= 0 && index < transitions.size() ? transitions[static_cast<std::size_t>(index)] : "normal";
  } else {
    e.transitionMode = Registry::instance().transitionId(get(e.layer, "transitionMode"));
  }
  auto state = std::make_shared<State>();
  state->clipId = clipId;
  state->clip = clip;
  const double in = num(clip, "inPoint"), out = num(clip, "outPoint"), clipDirection = num(clip, "direction");
  if (relative) state->position = in + *relative * (out - in);
  else if (saved) state->position = std::isfinite(saved->position) ? std::min(out, std::max(in, saved->position)) : in;
  else state->position = clipDirection < 0 ? out : in;
  const bool pinned = truthy(pin) && !(pin->isString() && pin->asString() == "pause");
  state->direction = pinned ? (clipDirection < 0 ? -1 : 1) : (saved && saved->direction ? saved->direction : (clipDirection < 0 ? -1 : 1));
  state->directionInput = get(clip, "direction") ? *get(clip, "direction") : Value();
  state->randomPhase = saved && saved->randomPhase ? saved->randomPhase : 0;
  state->travel = saved && saved->travel ? saved->travel : 0;
  state->completed = false;
  state->seed = seedFor(clipId);
  const auto source = clips_.find(clipId);
  const std::string sourceLayer = source != clips_.end() ? str(source->second.layer, "id") : "";
  state->sourceLayerId = !request.sourceLayerId.empty() ? request.sourceLayerId : !sourceLayer.empty() ? sourceLayer : e.layerId;
  state->originLayerId = !request.originLayerId.empty() ? request.originLayerId : !request.sourceLayerId.empty() ? request.sourceLayerId : !sourceLayer.empty() ? sourceLayer : e.layerId;
  state->voiceId = e.layerId + ":" + clipId;
  state->layerId = e.layerId;
  state->inputId = request.inputId;
  state->target = !request.target.empty() ? request.target : "own";
  state->triggerStyle = !request.triggerStyle.empty() ? request.triggerStyle : effectiveTriggerStyle(project_, clip);
  e.current = state;
  e.pending.reset();
  set(e.layer, "activeClipId", clipId);
}

void Transport::request(Entry& e, Value* clip, double beat, const Request& r) {
  const Value* projectQuantize = get(project_, "quantize");
  const double fallback = truthy(projectQuantize) && projectQuantize->isNumber() ? projectQuantize->asNumber() : 0;
  const double quantum = number(get(clip, "quantize"), fallback, 0, 128);
  const double target = quantum > kEps ? std::ceil((beat - kEps) / quantum) * quantum : beat;
  const std::string clipId = str(clip, "id");
  const auto source = clips_.find(clipId);
  Request options = r;
  if (options.sourceLayerId.empty()) options.sourceLayerId = source != clips_.end() ? str(source->second.layer, "id") : e.layerId;
  if (options.originLayerId.empty()) options.originLayerId = options.sourceLayerId;
  if (options.target.empty()) options.target = "own";
  if (options.triggerStyle.empty()) options.triggerStyle = effectiveTriggerStyle(project_, clip);
  if (target <= beat + kEps) {
    activate(e, clip, options);
  } else {
    Pending p;
    p.clipId = clipId;
    p.clip = clip;
    p.beat = target;
    p.sourceLayerId = options.sourceLayerId;
    p.originLayerId = options.originLayerId;
    p.target = options.target;
    p.triggerStyle = options.triggerStyle;
    p.inputId = options.inputId;
    p.voiceId = e.layerId + ":" + clipId;
    e.pending = p;
  }
}

Value Transport::triggerRouted(const std::string& sourceLayerId, const std::string& clipId, double now, const Value& options) {
  tick(now);
  const auto source = clips_.find(clipId);
  if (source == clips_.end() || str(source->second.layer, "id") != sourceLayerId) return Value();
  Value* clip = source->second.clip;
  const std::string target = choice(get(&options, "target"), kTargets, choice(get(clip, "clipTarget"), kTargets, choice(get(project_, "clipTarget"), kTargets, "own")));
  Entry* destination = target == "selected" ? entry(str(&options, "selectedLayerId")) : entry(sourceLayerId);
  if (target == "free") {
    destination = nullptr;
    if (const Value* layers = get(project_, "layers"); layers && layers->isArray())
      for (const Value& layer : layers->asArray()) {
        Entry* candidate = entry(str(&layer, "id"));
        if (candidate && !candidate->current && !candidate->pending) { destination = candidate; break; }
      }
  } else if (!destination) {
    destination = entry(sourceLayerId);
  }
  if (!destination) return Value();
  const Value* input = get(&options, "inputId");
  const Value inputId = input && input->isString() ? *input : Value();
  Request r;
  r.sourceLayerId = sourceLayerId;
  r.target = target;
  r.inputId = inputId;
  request(*destination, clip, beat_, r);
  return Object{{"layerId", destination->layerId}, {"sourceLayerId", sourceLayerId}, {"clipId", clipId}, {"voiceId", destination->layerId + ":" + clipId}, {"inputId", inputId}};
}

void Transport::applyDirection(Value& clip, const std::string& mode) {
  if (mode == "pause") { set(&clip, "paused", true); return; }
  set(&clip, "paused", false);
  set(&clip, "direction", mode == "backward" ? -1 : 1);
  set(&clip, "random", mode == "random");
  if (mode != "random" && isString(&clip, "loop", "random")) set(&clip, "loop", "loop");
}

std::string Transport::setGlobalDirection(const std::string& mode, bool pin) {
  if (!contains(kDirections, mode)) throw std::out_of_range("Invalid global playback direction.");
  sync();
  if (pin) set(project_, "directionPin", mode);
  for (const auto& id : order_) {
    Entry& e = entries_[id];
    for (auto* state : {e.current.get(), e.outgoing.get()})
      if (state && state->clip) {
        applyDirection(*state->clip, mode);
        if (mode != "pause") state->completed = false;
        direction(*state);
      }
  }
  return mode;
}

bool Transport::stop(const std::string& layerId) {
  sync();
  Entry* e = entry(layerId);
  if (!e) return false;
  if (e->current) remember(*e->current);
  e->current.reset();
  e->outgoing.reset();
  e->pending.reset();
  set(e->layer, "activeClipId", Value());
  return true;
}

bool Transport::release(const std::string& layerId, const std::string& clipId, const Value* inputId) {
  sync();
  bool released = false;
  for (const auto& id : order_) {
    Entry& e = entries_[id];
    auto matches = [&](const std::string& stateClip, const std::string& style, const std::string& source, const std::string& origin, const Value& stateInput) {
      return stateClip == clipId && style == "piano" && (source == layerId || origin == layerId || e.layerId == layerId) && (!inputId || strictEqual(*inputId, stateInput));
    };
    if (e.pending && matches(e.pending->clipId, e.pending->triggerStyle, e.pending->sourceLayerId, e.pending->originLayerId, e.pending->inputId)) { e.pending.reset(); released = true; }
    if (e.outgoing && matches(e.outgoing->clipId, e.outgoing->triggerStyle, e.outgoing->sourceLayerId, e.outgoing->originLayerId, e.outgoing->inputId)) { e.outgoing.reset(); released = true; }
    if (e.current && matches(e.current->clipId, e.current->triggerStyle, e.current->sourceLayerId, e.current->originLayerId, e.current->inputId)) {
      remember(*e.current);
      e.current.reset();
      e.outgoing.reset();
      set(e.layer, "activeClipId", Value());
      released = true;
    }
  }
  return released;
}

bool Transport::seek(const std::string& layerId, double normalized) {
  sync();
  Entry* e = entry(layerId);
  State* state = e ? e->current.get() : nullptr;
  if (!state || !std::isfinite(normalized)) return false;
  const double in = num(state->clip, "inPoint"), out = num(state->clip, "outPoint");
  state->position = std::min(out, std::max(in, normalized));
  state->completed = false;
  state->travel = 0;
  state->beatLoopWindow.reset();
  remember(*state);
  return true;
}

bool Transport::cue(const std::string& layerId, const Value& index) {
  sync();
  Entry* e = entry(layerId);
  Value* clip = e && e->current ? e->current->clip : nullptr;
  if (!clip || !index.isNumber() || index.asNumber() != std::floor(index.asNumber()) || !std::isfinite(index.asNumber())) return false;
  const Value* cues = get(clip, "cues");
  const double i = index.asNumber();
  if (!cues || !cues->isArray() || i < 0 || i >= cues->asArray().size() || !cues->asArray()[static_cast<std::size_t>(i)].isNumber()) return false;
  const double point = cues->asArray()[static_cast<std::size_t>(i)].asNumber();
  set(clip, "beatLoop", 0);
  return seek(layerId, point);
}

bool Transport::setCue(const std::string& layerId, const Value& index) {
  sync();
  Entry* e = entry(layerId);
  State* state = e ? e->current.get() : nullptr;
  if (!state || !index.isNumber() || index.asNumber() != std::floor(index.asNumber()) || index.asNumber() < 0 || index.asNumber() >= 6) return false;
  Value* cuesValue = const_cast<Value*>(get(state->clip, "cues"));
  if (!cuesValue || !cuesValue->isArray()) { set(state->clip, "cues", Array{}); cuesValue = const_cast<Value*>(get(state->clip, "cues")); }
  Array* cues = json::mutableArray(*cuesValue);
  const auto i = static_cast<std::size_t>(index.asNumber());
  while (cues->size() <= i) cues->push_back(Value());
  (*cues)[i] = state->position;
  return true;
}

// Ableton Link: keep the beat clock in phase within a bar; small drift eases out.
double Transport::syncBeat(double beat, const Value* quantum, double now) {
  if (!std::isfinite(beat)) return 0;
  tick(now);
  const double q = number(quantum, 4, 1, 64);
  const double offset = jsMod(beat - beat_ + q / 2, q) - q / 2;
  beat_ += std::abs(offset) > 0.25 ? offset : offset * 0.2;
  return offset;
}

void Transport::setExternalRate(const std::string& layerId, std::optional<double> rate) {
  if (!rate || !std::isfinite(*rate)) externalRates_.erase(layerId);
  else externalRates_[layerId] = std::min(16.0, std::max(0.0, *rate));
}

void Transport::resync(double now) {
  tick(now);
  beat_ = 0;
  for (const auto& id : order_) {
    Entry& e = entries_[id];
    if (!e.pending) continue;
    const Pending p = *e.pending;
    Request r{p.sourceLayerId, p.originLayerId, p.target, p.triggerStyle, p.inputId};
    if (p.clip) request(e, p.clip, 0, r);
  }
}

Value Transport::getState(const std::string& layerId) {
  sync();
  Entry* e = entry(layerId);
  if (!e) return Value();
  State* state = e->current.get();
  const bool paused = truthy(project_, "paused") || (state && (truthy(state->clip, "paused") || (get(state->clip, "direction") && get(state->clip, "direction")->isNumber() && num(state->clip, "direction") == 0)));
  return Object{{"clipId", state ? Value(state->clipId) : Value()},
                {"position", state && state->position ? state->position : 0},
                {"sourceLayerId", state && !state->sourceLayerId.empty() ? Value(state->sourceLayerId) : Value()},
                {"voiceId", state && !state->voiceId.empty() ? Value(state->voiceId) : Value()},
                {"inputId", state && truthy(&state->inputId) ? state->inputId : Value()},
                {"time", state ? state->position * num(state->clip, "duration") : 0},
                {"direction", state && state->direction ? state->direction : 0},
                {"paused", paused},
                {"completed", state && state->completed},
                {"pendingClipId", e->pending ? Value(e->pending->clipId) : Value()}};
}

double Transport::rate(const State& state) const {
  const Value* clip = state.clip;
  if (truthy(clip, "paused") || (get(clip, "direction") && get(clip, "direction")->isNumber() && num(clip, "direction") == 0)) return 0;
  const auto ext = externalRates_.find(state.layerId);
  const double external = ext != externalRates_.end() ? ext->second : 1;
  if (truthy(clip, "beatSync")) {
    const Value* speed = get(clip, "bpmSpeed");
    const double bpmSpeed = speed && speed->isNumber() && std::find(kBpmSpeeds.begin(), kBpmSpeeds.end(), speed->asNumber()) != kBpmSpeeds.end() ? speed->asNumber() : 1;
    return external * (number(get(project_, "bpm"), 120, 20, 999) / 60 / number(get(clip, "beats"), 16, 0.03125, 4096) * bpmSpeed);
  }
  const auto group = speeds_.find(state.layerId);
  return external * (number(get(clip, "speed"), 1, 0, 16) * number(get(clip, "stretch"), 1, 0.0001, 10000) * number(get(project_, "speed"), 1, 0, 16) *
                     (group != speeds_.end() ? group->second : 1) / number(get(clip, "duration"), 8, 0.01, 86400));
}

double Transport::direction(State& state) {
  // state.directionInput !== state.clip.direction
  const Value* clipDirection = get(state.clip, "direction");
  const Value current = clipDirection ? *clipDirection : Value();
  if (!strictEqual(state.directionInput, current)) {
    if (truthy(clipDirection)) state.direction = num(clipDirection) < 0 ? -1 : 1;
    state.directionInput = current;
  }
  return state.direction;
}

Transport::State::Window Transport::bounds(State& state) {
  const Value* clip = state.clip;
  const Value* beatLoop = get(clip, "beatLoop");
  const double length = truthy(clip, "beatSync") && beatLoop && beatLoop->isNumber() && std::find(kBeatLoops.begin(), kBeatLoops.end(), beatLoop->asNumber()) != kBeatLoops.end() ? beatLoop->asNumber() : 0;
  const double in = num(clip, "inPoint"), out = num(clip, "outPoint");
  if (!length) {
    state.beatLoopWindow.reset();
    return {"", in, out, false};
  }
  const std::string key = json::serialize(Array{length, *get(clip, "beats"), in, out});
  if (!state.beatLoopWindow || state.beatLoopWindow->key != key) {
    // Capture the subdivision containing the playhead on a grid anchored at the in point.
    const double beats = num(clip, "beats");
    const double width = length / beats;
    const double position = std::min(out - kEps, std::max(in, state.position - (direction(state) < 0 ? kEps : 0)));
    const double subdivision = std::floor(std::max(0.0, position - in) / width + kEps);
    const double lo = in + subdivision * width;
    state.beatLoopWindow = State::Window{key, lo, std::min(out, lo + width), true};
    state.completed = false;
    state.travel = 0;
  }
  return *state.beatLoopWindow;
}

void Transport::advanceState(State* state, double seconds, bool forceLoop) {
  if (!state || seconds <= 0 || !state->clip) return;
  const Value* clip = state->clip;
  const State::Window b = bounds(*state);
  const double r = rate(*state);
  const double dir = direction(*state);
  if (!r || state->completed) return;
  state->travel += seconds * r;
  const double lo = b.lo, hi = b.hi, span = std::max(0.000001, hi - lo);
  state->position = std::isfinite(state->position) ? std::min(hi, std::max(lo, state->position)) : lo;
  if (truthy(clip, "random") || isString(clip, "loop", "random")) {
    if (truthy(clip, "randomInterval")) {
      // Play normally between jumps; every Interval jump up to Distance away.
      const double interval = num(clip, "randomInterval");
      const double perSecond = truthy(clip, "beatSync") ? number(get(project_, "bpm"), 120, 20, 999) / 60 / interval
                                                        : number(get(clip, "speed"), 1, 0, 16) * number(get(project_, "speed"), 1, 0, 16) / interval;
      state->randomPhase += seconds * perSecond;
      const double step = std::floor(state->randomPhase + kEps);
      if (!state->randomStep || step != *state->randomStep) {
        state->randomStep = step;
        const double unit = truthy(clip, "beatSync") ? 1 / number(get(clip, "beats"), 16, 0.03125, 4096) : 1 / number(get(clip, "duration"), 8, 0.01, 86400);
        const Value* distance = get(clip, "randomDistance");
        const double reach = std::min(span, !distance || distance->isNull() ? span : num(distance) * unit);
        state->position = lo + jsMod(state->position - lo + (randomAt(state->seed, step) * 2 - 1) * reach, span);
      } else {
        state->position = lo + jsMod(state->position - lo + r * seconds * dir, span);
      }
      return;
    }
    if (truthy(clip, "beatSync")) {
      state->randomPhase += seconds * num(project_, "bpm") / 60;
      const double beatIndex = std::floor(state->randomPhase + kEps);
      const double beats = num(clip, "beats");
      const double count = std::max(1.0, std::ceil(span * beats));
      const double offset = std::floor(randomAt(state->seed, beatIndex) * count) + jsMod(state->randomPhase, 1) * dir;
      state->position = lo + jsMod(offset / beats, span);
    } else {
      state->randomPhase += seconds * num(clip, "speed") * num(project_, "speed") * 25;
      state->position = lo + randomAt(state->seed, std::floor(state->randomPhase + kEps)) * span;
    }
    return;
  }
  const double next = state->position - lo + r * seconds * dir;
  if (isString(clip, "loop", "pingpong")) {
    const double phase = dir > 0 ? state->position - lo : 2 * span - (state->position - lo);
    const double progress = jsMod(phase + r * seconds, 2 * span);
    state->position = lo + (progress <= span ? progress : 2 * span - progress);
    state->direction = progress < span ? 1 : -1;
  } else if ((isString(clip, "loop", "once") || isString(clip, "loop", "once-clear")) && !forceLoop && !b.looping) {
    state->position = lo + std::min(span, std::max(0.0, next));
  } else {
    state->position = lo + jsMod(next, span);
  }
}

std::string Transport::autoMode(const Entry& e) const {
  const Value* mode = e.current ? get(e.current->clip, "autoPilot") : nullptr;
  if (!truthy(mode) || (mode->isString() && mode->asString() == "inherit")) return str(e.layer, "autoPilot");
  return mode->isString() ? mode->asString() : "";
}

Value* Transport::nextClip(Entry& e, const std::string& mode) {
  const std::string currentId = e.current->clipId;
  const auto source = clips_.find(currentId);
  Value* sourceLayer = source != clips_.end() ? source->second.layer : e.layer;
  Value* clipsValue = const_cast<Value*>(get(sourceLayer, "clips"));
  std::vector<Value*> clips;
  if (const Value* decks = get(project_, "decks"); decks && decks->isArray() && clipsValue)
    for (const Value& deck : decks->asArray()) {
      Value* row = const_cast<Value*>(get(clipsValue, str(&deck, "id").c_str()));
      Array* slots = row ? json::mutableArray(*row) : nullptr;
      if (!slots || std::none_of(slots->begin(), slots->end(), [&](const Value& c) { return c.isObject() && str(&c, "id") == currentId; })) continue;
      for (Value& c : *slots) if (c.isObject()) clips.push_back(&c);
      break;
    }
  if (clips.empty()) return nullptr;
  std::ptrdiff_t index = -1;
  for (std::size_t i = 0; i < clips.size(); ++i) if (str(clips[i], "id") == currentId) { index = static_cast<std::ptrdiff_t>(i); break; }
  if (mode == "random") {
    std::vector<Value*> alternatives;
    for (Value* c : clips) if (str(c, "id") != currentId) alternatives.push_back(c);
    const double pick = std::floor(randomAt(e.current->seed, ++e.sequence) * alternatives.size());
    return pick >= 0 && pick < alternatives.size() ? alternatives[static_cast<std::size_t>(pick)] : e.current->clip;
  }
  const double n = static_cast<double>(clips.size());
  return clips[static_cast<std::size_t>(jsMod(static_cast<double>(index) + (mode == "previous" ? -1 : 1), n))];
}

void Transport::advanceLayer(Entry& e, double seconds, double beat) {
  const double beatRate = number(get(project_, "bpm"), 120, 20, 999) / 60;
  double remaining = seconds;
  // A bad project or suspended machine must never lock the performance thread.
  for (int events = 0; remaining > kEps && events < 512; ++events) {
    std::shared_ptr<State> state = e.current;
    const std::string mode = autoMode(e);
    const bool automatic = contains(kAuto, mode) && mode != "off";
    const bool looping = state && state->clip && bounds(*state).looping;
    double endTime = kInf;
    if (state && state->clip && !looping && !state->completed && !e.pending && (automatic || isString(state->clip, "loop", "once") || isString(state->clip, "loop", "once-clear"))) {
      const double r = rate(*state);
      const Value* clip = state->clip;
      const double distance = truthy(clip, "random") || isString(clip, "loop", "random") ? num(clip, "outPoint") - num(clip, "inPoint") - state->travel
                              : direction(*state) < 0 ? state->position - num(clip, "inPoint")
                                                      : num(clip, "outPoint") - state->position;
      if (r > 0) endTime = std::max(0.0, distance / r);
    }
    const double queueTime = e.pending ? std::max(0.0, (e.pending->beat - beat) / beatRate) : kInf;
    const double step = std::min({remaining, endTime, queueTime});
    advanceState(state.get(), step, e.pending.has_value() || automatic);
    advanceState(e.outgoing.get(), step, true);
    e.elapsed += step;
    if (e.elapsed >= e.fade) e.outgoing.reset();
    remaining = std::max(0.0, remaining - step);
    beat += step * beatRate;
    if (queueTime <= step + kEps && e.pending) {
      const Pending p = *e.pending;
      Request r{p.sourceLayerId, p.originLayerId, p.target, p.triggerStyle, p.inputId};
      if (p.clip) activate(e, p.clip, r);
      else e.pending.reset();
    } else if (endTime <= step + kEps && state) {
      if (automatic) {
        Value* next = nextClip(e, mode);
        if (next) { Request r; r.target = "selected"; request(e, next, beat, r); }
        else state->completed = true;
      } else if (isString(state->clip, "loop", "once-clear")) {
        remember(*state);
        e.current.reset();
        e.outgoing.reset();
        set(e.layer, "activeClipId", Value());
      } else {
        state->position = direction(*state) < 0 ? num(state->clip, "inPoint") : num(state->clip, "outPoint");
        state->completed = true;
      }
    } else {
      break;
    }
  }
  if (remaining > kEps) {
    advanceState(e.current.get(), remaining, true);
    advanceState(e.outgoing.get(), remaining, true);
    e.elapsed += remaining;
    if (e.elapsed >= e.fade) e.outgoing.reset();
  }
}

Value Transport::tick(double nowSeconds) {
  sync();
  if (!std::isfinite(nowSeconds)) nowSeconds = lastTime_ ? *lastTime_ : 0;
  const double bpm = number(get(project_, "bpm"), 120, 20, 999);
  if (!lastTime_) { lastTime_ = nowSeconds; beat_ = nowSeconds * bpm / 60; }
  const double now = std::max(*lastTime_, nowSeconds);
  const double delta = truthy(project_, "paused") ? 0 : now - *lastTime_;
  lastTime_ = now;
  if (delta > 0) {
    for (const auto& id : order_) advanceLayer(entries_[id], delta, beat_);
    beat_ += delta * bpm / 60;
  }
  Array frames;
  auto frame = [&](Entry& e, State& state, double weight, bool incoming) {
    const Value* clip = state.clip;
    const double duration = num(clip, "duration");
    const double r = truthy(project_, "paused") || state.completed ? 0 : rate(state) * duration;
    Object out{{"layerId", e.layerId}, {"clipId", state.clipId}, {"voiceId", state.voiceId}, {"sourceLayerId", state.sourceLayerId}, {"position", state.position},
               {"time", state.position * duration}, {"weight", weight}, {"transitionMode", e.outgoing ? e.transitionMode : "normal"}};
    if (e.outgoing) {
      out["transitionProgress"] = std::min(1.0, e.elapsed / e.fade);
      out["transitionIncoming"] = incoming;
    }
    out["direction"] = direction(state);
    out["rate"] = r;
    out["playing"] = r > 0 && ((!truthy(clip, "random") && !isString(clip, "loop", "random")) || truthy(clip, "beatSync"));
    return Value(out);
  };
  for (const auto& id : order_) {
    Entry& e = entries_[id];
    if (!e.current || !e.current->clip) continue;
    const double weight = e.outgoing && e.fade > 0 ? std::min(1.0, e.elapsed / e.fade) : 1;
    if (e.outgoing && e.outgoing->clip) frames.push_back(frame(e, *e.outgoing, 1 - weight, false));
    frames.push_back(frame(e, *e.current, weight, true));
  }
  return frames;
}

void Transport::describe(Value& frames) {
  Array* list = json::mutableArray(frames);
  if (!list) return;
  for (Value& voice : *list) {
    const auto found = entries_.find(str(&voice, "layerId"));
    if (found == entries_.end()) continue;
    Entry& e = found->second;
    const std::string id = str(&voice, "voiceId");
    const bool leaving = e.outgoing && e.outgoing->voiceId == id && !(e.current && e.current->voiceId == id);
    State* state = leaving ? e.outgoing.get() : e.current.get();
    if (!state || !state->clip) continue;
    const Value* clip = state->clip;
    const State::Window window = bounds(*state);
    const std::string mode = autoMode(e);
    const bool automatic = contains(kAuto, mode) && mode != "off";
    const bool once = isString(clip, "loop", "once") || isString(clip, "loop", "once-clear");
    std::string end = isString(clip, "loop", "pingpong") ? "bounce" : "loop";
    if (truthy(clip, "random") || isString(clip, "loop", "random")) end = truthy(clip, "randomInterval") || truthy(clip, "beatSync") ? "loop" : "hold";
    // Where the clip ends something follows, and that is decided here.
    else if (!leaving && !e.pending && !window.looping && (once || automatic)) end = "stop";
    Object play{{"length", num(clip, "duration")}, {"from", window.lo}, {"to", window.hi}, {"end", end}};
    if (e.outgoing && e.fade > 0) play["fade"] = e.fade;
    set(&voice, "play", play);
  }
}

}  // namespace prism::logic
