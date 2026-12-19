#include "logic/apc_manager.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <set>

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr int kColumns = 8, kRows = 5, kStrips = 8;
const char* kBusOrder[] = {"none", "A", "B"};  // layer.group

const Value* field(const Value* v, const char* key) { return v && v->isObject() ? v->find(key) : nullptr; }
const Value* item(const Value* v, double index) {
  if (!v || !v->isArray() || !(index >= 0) || index != std::floor(index) || index >= double(v->asArray().size())) return nullptr;
  return &v->asArray()[static_cast<std::size_t>(index)];
}
bool truthy(const Value* v) {
  if (!v || v->isNull()) return false;
  if (v->isBool()) return v->asBool();
  if (v->isNumber()) return v->asNumber() != 0 && !std::isnan(v->asNumber());
  if (v->isString()) return !v->asString().empty();
  return true;
}
// a === b for JSON values; a missing field is undefined.
bool strictEqual(const Value* a, const Value* b) {
  if (!a || !b) return !a && !b;
  if (a->isNull() || b->isNull()) return a->isNull() && b->isNull();
  if (a->isString() && b->isString()) return a->asString() == b->asString();
  if (a->isNumber() && b->isNumber()) return a->asNumber() == b->asNumber();
  if (a->isBool() && b->isBool()) return a->asBool() == b->asBool();
  return false;  // objects are never the same object here
}
Value orNull(const Value* v) { return v ? *v : Value(); }
// Number(value) || 0
double numberOr0(const Value* v) {
  double n = NAN;
  if (!v || v->isNull()) n = 0;
  else if (v->isNumber()) n = v->asNumber();
  else if (v->isBool()) n = v->asBool() ? 1 : 0;
  else if (v->isString()) {
    const std::string& s = v->asString();
    const auto first = s.find_first_not_of(" \t\n\r\f\v"), last = s.find_last_not_of(" \t\n\r\f\v");
    if (first == std::string::npos) n = 0;
    else {
      const std::string t = s.substr(first, last - first + 1);
      char* end = nullptr;
      const double parsed = std::strtod(t.c_str(), &end);
      const bool hex = t.size() > 1 && (t[1] == 'x' || t[1] == 'X');
      if (end == t.c_str() + t.size() && !hex && t.find_first_of("nN") == std::string::npos) n = parsed;
      else if (t == "Infinity" || t == "+Infinity") n = INFINITY;
      else if (t == "-Infinity") n = -INFINITY;
    }
  }
  return std::isnan(n) || n == 0 ? 0 : n;
}
std::string text(const Value* v) { return v && v->isString() ? v->asString() : ""; }
// String(number) for the small integers used in hold keys.
std::string integer(double n) { return std::to_string(static_cast<long long>(n)); }
}  // namespace

ApcDevice* ApcManager::find(const std::string& key) {
  for (auto& device : devices_) if (device->key == key) return device.get();
  return nullptr;
}

void ApcManager::scan(const std::vector<MidiPortInfo>& inputs, const std::vector<MidiPortInfo>& outputs) {
  std::vector<const MidiPortInfo*> liveOutputs;
  for (const auto& port : outputs) if (port.live) liveOutputs.push_back(&port);
  std::set<std::string> seen;
  for (const auto& input : inputs) {
    if (!input.live) continue;
    const ApcModel* model = matchApcModel(input.name);
    if (!model) continue;
    const std::string key = !input.name.empty() ? input.name : input.id;
    seen.insert(key);
    std::set<int> taken;
    for (const auto& device : devices_) if (device->key != key) taken.insert(device->outputUid);
    int output = -1;
    for (const auto* port : liveOutputs) if (port->hasName == input.hasName && port->name == input.name && !taken.count(port->uid)) { output = port->uid; break; }
    if (output < 0)
      for (const auto* port : liveOutputs) if (matchApcModel(port->name) == model && !taken.count(port->uid)) { output = port->uid; break; }
    ApcDevice* device = find(key);
    if (!device) {
      auto created = std::make_unique<ApcDevice>();
      created->key = key;
      created->name = !input.name.empty() ? input.name : model->name;
      created->model = *model;
      created->outputUid = output;
      device = created.get();
      devices_.push_back(std::move(created));
    } else if (device->outputUid != output) {
      device->outputUid = output;
      device->ready = false;
    }
    device->inputUid = input.uid;
    if (host_.isEnabled(model->id) && !device->ready && device->outputUid >= 0) introduce(*device);
  }
  devices_.erase(std::remove_if(devices_.begin(), devices_.end(), [&](const auto& device) { return !seen.count(device->key); }), devices_.end());
  host_.devicesChanged();
}

void ApcManager::introduce(ApcDevice& device) {
  send(device, {0xf0, 0x7e, 0x00, 0x06, 0x01, 0xf7});
  enterHostMode(device, device.deviceId.isNull() ? 0x7f : device.deviceId.asNumber());
}

void ApcManager::enterHostMode(ApcDevice& device, double deviceId) {
  device.hostMode = send(device, apcIntroduction(device.model, 0x41, deviceId), {device.key, SendEffect::HostMode, {}, {}});
  for (const auto& message : apcRingSetup(device.model)) send(device, {message[0], message[1], message[2]});
  device.sent.clear();
  device.ready = true;
  host_.devicesChanged();
}

bool ApcManager::send(ApcDevice& device, const std::vector<double>& message, SendEffect effect) {
  if (device.outputUid < 0) return false;
  effect_ = std::move(effect);
  return host_.send(device.outputUid, message);
}

void ApcManager::undo(const SendEffect& effect) {
  ApcDevice* device = find(effect.device);
  if (!device) return;
  if (effect.kind == SendEffect::HostMode) device->hostMode = false;
  else if (effect.kind == SendEffect::Sent) {
    if (effect.previous) device->sent[effect.key] = *effect.previous;
    else device->sent.erase(effect.key);
  }
}

void ApcManager::setEnabled(const std::string& modelId, bool enabled) {
  for (auto& device : devices_) {
    if (device->model.id != modelId) continue;
    if (enabled) { device->ready = false; if (device->outputUid >= 0) introduce(*device); }
    else blank(device.get());
  }
}

bool ApcManager::handle(const std::vector<double>& data, const std::string& inputName) {
  ApcDevice* device = find(inputName);
  if (!device || !host_.isEnabled(device->model.id)) return false;
  if (!data.empty() && data[0] == 0xf0) {
    const Value id = apcIdentityDeviceId(device->model, data);
    if (!id.isNull()) { device->deviceId = id; enterHostMode(*device, id.asNumber()); }
    return true;
  }
  const Value event = apcDecode(data, device->model);
  if (event.isNull()) return false;
  dispatch(*device, event);
  return true;
}

// Grid rows are layers from the top of the clip bank down, like the screen.
const Value* ApcManager::layerForRow(const ApcDevice& device, double row) {
  const Value* layers = field(&host_.project(), "layers");
  if (!layers || !layers->isArray()) return nullptr;
  const double index = device.rowOffset + row;
  const auto count = layers->asArray().size();
  if (!(index >= 0) || index >= double(count)) return nullptr;
  const Value& layer = layers->asArray()[count - 1 - static_cast<std::size_t>(index)];
  return truthy(&layer) ? &layer : nullptr;
}

const Value* ApcManager::stripLayer(double strip) {
  const Value* layer = item(field(&host_.project(), "layers"), strip);
  return truthy(layer) ? layer : nullptr;
}

void ApcManager::scroll(ApcDevice& device, double rows, double columns) {
  const Value& project = host_.project();
  const Value* layers = field(&project, "layers");
  const double layerCount = layers && layers->isArray() ? double(layers->asArray().size()) : 0;
  const Value* columnsValue = field(&project, "columns");
  const double columnCount = truthy(columnsValue) && columnsValue->isNumber() ? columnsValue->asNumber() : 8;
  device.rowOffset = static_cast<int>(std::max(0.0, std::min(std::max(0.0, layerCount - kRows), device.rowOffset + rows)));
  device.columnOffset = static_cast<int>(std::max(0.0, std::min(std::max(0.0, columnCount - kColumns), device.columnOffset + columns)));
  host_.devicesChanged();
}

void ApcManager::dispatch(ApcDevice& device, const Value& event) {
  const std::string kind = text(field(&event, "kind"));
  const bool pressed = truthy(field(&event, "pressed"));
  auto number = [&](const char* key) { const Value* v = field(&event, key); return v && v->isNumber() ? v->asNumber() : 0.0; };
  auto holdId = [&](const std::string& key) { return "apc:" + device.key + ":" + key + ":" + host_.nowText(); };
  auto act = [&](const std::string& name, Array args) { host_.action(name, std::move(args)); };
  auto layerId = [](const Value* layer) { return orNull(field(layer, "id")); };
  if (kind == "pad") {
    const Value* layer = layerForRow(device, number("row"));
    if (!layer) return;
    const std::string key = "pad:" + integer(number("column")) + ":" + integer(number("row"));
    if (!pressed) {
      const auto hold = device.holds.find(key);
      if (hold != device.holds.end()) {
        const ApcDevice::Hold held = hold->second;
        device.holds.erase(hold);
        act("clip", Array{layerId(layer), held.hasClip ? held.clipId : Value(), false, held.inputId});
      }
      return;
    }
    const Value clips = host_.clipsOf(*layer);
    const Value* clip = item(&clips, device.columnOffset + number("column"));
    if (!truthy(clip)) clip = nullptr;
    if (device.shift) { if (clip) act("selectClip", Array{layerId(layer), orNull(field(clip, "id"))}); return; }
    // An empty slot clears the layer, as in Resolume.
    if (!clip) { act("clearLayer", Array{layerId(layer)}); return; }
    const std::string inputId = holdId(key);
    device.holds[key] = {orNull(field(clip, "id")), field(clip, "id") != nullptr, inputId};
    act("clip", Array{layerId(layer), orNull(field(clip, "id")), true, inputId});
    return;
  }
  if (kind == "clipStop") {
    // The row under the grid triggers the column above it.
    const std::string key = "column:" + integer(number("column"));
    const double column = device.columnOffset + number("column");
    if (pressed) {
      const std::string inputId = holdId(key);
      device.holds[key] = {Value(), false, inputId};
      act("column", Array{column, true, inputId});
    } else if (const auto hold = device.holds.find(key); hold != device.holds.end()) {
      const std::string inputId = hold->second.inputId;
      device.holds.erase(hold);
      act("column", Array{column, false, inputId});
    }
    return;
  }
  if (kind == "scene") {
    if (!pressed) return;
    const double row = number("row");
    if (device.shift) {
      // Shift + scene 1-4 scrolls the window (the APC20 has no bank buttons); 5 resets it.
      if (row == 0) scroll(device, -1, 0);
      else if (row == 1) scroll(device, 1, 0);
      else if (row == 2) scroll(device, 0, -1);
      else if (row == 3) scroll(device, 0, 1);
      else scroll(device, -device.rowOffset, -device.columnOffset);
      return;
    }
    // Scene Launch at the end of a row clears that row's layer.
    if (const Value* layer = layerForRow(device, row)) act("clearLayer", Array{layerId(layer)});
    return;
  }
  if (kind == "trackSelect" || kind == "activator" || kind == "solo" || kind == "arm" || kind == "fader") {
    const Value* layer = stripLayer(number("strip"));
    if (!layer) return;
    const std::string id = text(field(layer, "id"));
    if (kind == "fader") { act("setParam", Array{"layer/" + id + "/opacity", number("value")}); return; }
    if (!pressed) return;
    if (kind == "trackSelect") act("selectLayer", Array{layerId(layer)});
    else if (kind == "activator") act("setParam", Array{"layer/" + id + "/bypass", truthy(field(layer, "bypass")) ? 0 : 1});
    else if (kind == "solo") act("setParam", Array{"layer/" + id + "/solo", truthy(field(layer, "solo")) ? 0 : 1});
    else {
      const Value* bus = field(layer, "group");
      const std::string current = truthy(bus) && bus->isString() ? bus->asString() : truthy(bus) ? "?" : "none";
      int index = -1;
      for (int i = 0; i < 3; ++i) if (current == kBusOrder[i]) index = i;
      act("setBus", Array{layerId(layer), kBusOrder[(index + 1) % 3]});
    }
    return;
  }
  if (kind == "master") { act("setParam", Array{"composition/masterOpacity", number("value")}); return; }
  if (kind == "crossfader") { act("setParam", Array{"composition/crossfader", number("value")}); return; }
  if (kind == "cueLevel") { act("adjust", Array{"composition/speed", number("delta") * (device.shift ? 0.05 : 0.01)}); return; }
  if (kind == "trackKnob") { act("dashboard", Array{"composition", Value(), number("index"), number("value")}); return; }
  if (kind == "deviceKnob") {
    const Value selection = host_.selection();
    if (device.deviceLayer) act("dashboard", Array{"layer", orNull(field(&selection, "layerId")), number("index"), number("value")});
    else act("dashboard", Array{"clip", orNull(field(&selection, "clipId")), number("index"), number("value")});
    return;
  }
  if (kind == "footswitch") { if (pressed) act("stepColumn", Array{1}); return; }
  if (kind == "button") button(device, text(field(&event, "name")), pressed);
}

void ApcManager::button(ApcDevice& device, const std::string& name, bool pressed) {
  auto act = [&](const std::string& action, Array args = {}) { host_.action(action, std::move(args)); };
  if (name == "shift") { device.shift = pressed; return; }
  if (!pressed) return;
  const bool page = device.shift;
  if (name == "up") scroll(device, page ? -kRows : -1, 0);
  else if (name == "down") scroll(device, page ? kRows : 1, 0);
  else if (name == "left") scroll(device, 0, page ? -kColumns : -1);
  else if (name == "right") scroll(device, 0, page ? kColumns : 1);
  else if (name == "stopAll") act("clearAll");
  else if (name == "master") act("selectComposition");
  else if (name == "play") act("setPaused", Array{false});
  else if (name == "stop") { if (page) act("resync"); else act("setPaused", Array{true}); }
  else if (name == "record") act("toggleRecording");
  else if (name == "tap") act("tap");
  else if (name == "nudgeUp") act("nudgeBpm", Array{page ? 1 : 0.1});
  else if (name == "nudgeDown") act("nudgeBpm", Array{page ? -1 : -0.1});
  else if (name == "metronome") act("resync");
  else if (name == "clipTrack") device.deviceLayer = !device.deviceLayer;
  else if (name == "deviceLeft") act("stepColumn", Array{-1});
  else if (name == "deviceRight") act("stepColumn", Array{1});
  else if (name == "overdub") act("toggleBlackout");
  else if (name == "pan") act("selectDeck", Array{0});
  else if (name == "sendA") act("selectDeck", Array{1});
  else if (name == "sendB") act("selectDeck", Array{2});
  else if (name == "sendC") act("selectDeck", Array{3});
}

Value ApcManager::view(const ApcDevice& device) {
  const Value& project = host_.project();
  const Value selection = host_.selection();
  const Value* columnsValue = field(&project, "columns");
  const double columnCount = truthy(columnsValue) && columnsValue->isNumber() ? columnsValue->asNumber() : 8;
  Array pads, rows, columns(kColumns, Value("empty")), strips;
  for (int row = 0; row < kRows; ++row) {
    const Value* layer = layerForRow(device, row);
    const Value state = layer ? host_.layerState(text(field(layer, "id"))) : Value();
    const Value clips = layer ? host_.clipsOf(*layer) : Value(Array{});
    Array line;
    for (int offset = 0; offset < kColumns; ++offset) {
      const double column = device.columnOffset + offset;
      const Value* clip = column < columnCount ? item(&clips, column) : nullptr;
      if (!truthy(clip)) { line.push_back("empty"); continue; }
      columns[offset] = "loaded";
      const Value* id = field(clip, "id");
      if (strictEqual(field(&state, "clipId"), id)) line.push_back("playing");
      else if (strictEqual(field(&state, "pendingClipId"), id)) line.push_back("queued");
      else line.push_back("loaded");
    }
    pads.push_back(line);
    rows.push_back(Object{{"playing", truthy(field(&state, "clipId"))}});
  }
  for (int strip = 0; strip < kStrips; ++strip) {
    const Value* layer = stripLayer(strip);
    if (!layer) { strips.push_back(Object{{"exists", false}}); continue; }
    const Value* bus = field(layer, "group");
    const std::string busName = bus && bus->isString() ? bus->asString() : "";
    strips.push_back(Object{{"exists", true}, {"active", !truthy(field(layer, "bypass"))}, {"selected", strictEqual(field(layer, "id"), field(&selection, "layerId"))},
                            {"solo", truthy(field(layer, "solo"))}, {"bus", busName == "A" ? "a" : busName == "B" ? "b" : "none"}});
  }
  auto dials = [](const Value* owner) {
    Array out;
    for (int i = 0; i < 8; ++i) out.push_back(numberOr0(field(item(field(owner, "dashboard"), i), "value")));
    return out;
  };
  Value deviceOwner;
  if (device.deviceLayer) {
    if (const Value* layers = field(&project, "layers"); layers && layers->isArray())
      for (const Value& layer : layers->asArray()) if (strictEqual(field(&layer, "id"), field(&selection, "layerId"))) { deviceOwner = layer; break; }
  } else {
    deviceOwner = host_.findClip(orNull(field(&selection, "clipId")));
  }
  Array decks;
  if (const Value* list = field(&project, "decks"); list && list->isArray())
    for (std::size_t i = 0; i < list->asArray().size() && i < 4; ++i) decks.push_back(strictEqual(field(&list->asArray()[i], "id"), field(&project, "selectedDeckId")));
  return Object{{"pads", pads}, {"rows", rows}, {"columns", columns}, {"strips", strips}, {"decks", decks},
                {"playing", !truthy(field(&project, "paused"))}, {"recording", host_.recording()}, {"blackout", truthy(field(&project, "blackout"))},
                {"deviceLayer", device.deviceLayer}, {"trackRings", dials(&project)}, {"deviceRings", dials(&deviceOwner)}};
}

void ApcManager::sync() {
  for (auto& device : devices_) {
    if (!device->ready || device->outputUid < 0 || !host_.isEnabled(device->model.id)) continue;
    for (const auto& [key, message] : apcLedFrame(device->model, view(*device))) {
      const auto found = device->sent.find(key);
      if (found != device->sent.end() && found->second == message[2]) continue;
      SendEffect effect{device->key, SendEffect::Sent, key, found != device->sent.end() ? std::optional<double>(found->second) : std::nullopt};
      const double value = message[2];
      // Recorded first: a host that confirms later can undo it with the effect.
      device->sent[key] = value;
      if (!send(*device, {message[0], message[1], message[2]}, effect)) undo(effect);
    }
  }
}

void ApcManager::blank(ApcDevice* only) {
  for (auto& device : devices_) {
    if (only && device.get() != only) continue;
    if (device->outputUid < 0) continue;
    for (const auto& [key, message] : apcLedFrame(device->model, Object{})) send(*device, {message[0], message[1], message[2]});
    device->sent.clear();
    device->ready = false;
  }
}

Value ApcManager::window(const ApcDevice& device) {
  const Value* layers = field(&host_.project(), "layers");
  const int total = layers && layers->isArray() ? static_cast<int>(layers->asArray().size()) : 0;
  const int top = total - device.rowOffset, bottom = std::max(1, top - kRows + 1);
  return Object{{"top", std::max(0, top)}, {"bottom", bottom}, {"firstColumn", device.columnOffset + 1}, {"lastColumn", device.columnOffset + kColumns}};
}

Value ApcManager::status() {
  Array out;
  for (const auto& device : devices_)
    out.push_back(Object{{"key", device->key}, {"name", device->name}, {"model", device->model.id}, {"modelName", device->model.name},
                         {"connected", device->outputUid >= 0}, {"hostMode", device->hostMode}, {"enabled", host_.isEnabled(device->model.id)},
                         {"rowOffset", device->rowOffset}, {"columnOffset", device->columnOffset}, {"window", window(*device)}});
  return out;
}

}  // namespace prism::logic
