#include "logic/apc.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <regex>

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr int kColumns = 8, kRows = 5, kStrips = 8;

// NOTE in apc.js, in declaration order.
const std::vector<std::pair<const char*, int>>& notes() {
  static const std::vector<std::pair<const char*, int>> list = {
      {"pad", 0x35}, {"clipStop", 0x34}, {"trackSelect", 0x33}, {"activator", 0x32}, {"solo", 0x31}, {"arm", 0x30}, {"scene", 0x52}, {"stopAll", 0x51},
      {"master", 0x50}, {"clipTrack", 0x3a}, {"deviceOnOff", 0x3b}, {"deviceLeft", 0x3c}, {"deviceRight", 0x3d}, {"detail", 0x3e}, {"quantize", 0x3f},
      {"overdub", 0x40}, {"metronome", 0x41}, {"pan", 0x57}, {"sendA", 0x58}, {"sendB", 0x59}, {"sendC", 0x5a}, {"play", 0x5b}, {"stop", 0x5c},
      {"record", 0x5d}, {"up", 0x5e}, {"down", 0x5f}, {"right", 0x60}, {"left", 0x61}, {"shift", 0x62}, {"tap", 0x63}, {"nudgeUp", 0x64}, {"nudgeDown", 0x65}};
  return list;
}
int note(const char* name) {
  for (const auto& [key, value] : notes()) if (std::string(key) == name) return value;
  return -1;
}
const std::vector<std::pair<const char*, int>> kCc = {{"fader", 0x07}, {"master", 0x0e}, {"crossfader", 0x0f}, {"cueLevel", 0x2f}, {"trackKnob", 0x30},
                                                      {"trackRing", 0x38}, {"deviceKnob", 0x10}, {"deviceRing", 0x18}, {"footswitch", 0x40}};
const std::vector<std::pair<const char*, int>> kLed = {{"off", 0}, {"green", 1}, {"greenBlink", 2}, {"red", 3}, {"redBlink", 4},
                                                       {"amber", 5}, {"amberBlink", 6}, {"on", 1}, {"blink", 2}};
constexpr int Off = 0, On = 1, Blink = 2, Red = 3, Amber = 5, GreenBlink = 2, Green = 1;
constexpr int Fader = 0x07, Master = 0x0e, Crossfader = 0x0f, CueLevel = 0x2f, TrackKnob = 0x30, TrackRing = 0x38, DeviceKnob = 0x10, DeviceRing = 0x18, Footswitch = 0x40;

// GLOBAL_BUTTONS: every NOTE but the grid, strips, shift and stop-all, by note number
// (a later name wins, as Map construction does).
const std::map<int, std::string>& globalButtons() {
  static const std::map<int, std::string> table = [] {
    std::map<int, std::string> out;
    const std::vector<std::string> skip = {"pad", "scene", "clipStop", "trackSelect", "activator", "solo", "arm", "shift", "stopAll"};
    for (const auto& [name, number] : notes())
      if (std::find(skip.begin(), skip.end(), name) == skip.end()) out[number] = name;
    return out;
  }();
  return table;
}

// JavaScript truthiness of a JSON value (undefined arrives as a missing key).
bool truthy(const Value* v) {
  if (!v || v->isNull()) return false;
  if (v->isBool()) return v->asBool();
  if (v->isNumber()) return v->asNumber() != 0 && !std::isnan(v->asNumber());
  if (v->isString()) return !v->asString().empty();
  return true;
}
const Value* field(const Value* v, const char* key) { return v && v->isObject() ? v->find(key) : nullptr; }
const Value* index(const Value* v, std::size_t i) { return v && v->isArray() && i < v->asArray().size() ? &v->asArray()[i] : nullptr; }
bool nullish(const Value* v) { return !v || v->isNull(); }
// ToInt32 for the bit operations on MIDI bytes.
std::int32_t toInt32(double value) {
  if (!std::isfinite(value)) return 0;
  const double wrapped = std::fmod(std::trunc(value), 4294967296.0);
  const double positive = wrapped < 0 ? wrapped + 4294967296.0 : wrapped;
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(positive));
}
double at(const std::vector<double>& data, std::size_t i) { return i < data.size() ? data[i] : 0; }
// Math.round: halves round up.
double jsRound(double value) {
  if (!std::isfinite(value)) return value;
  const double rounded = std::floor(value + 0.5);
  return rounded == 0 && (value < 0 || std::signbit(value)) ? -0.0 : rounded;
}
}  // namespace

const ApcModel& apc40() {
  static const ApcModel model{"apc40", "Akai APC40", 0x73, 0x62, true, true, true, true, true};
  return model;
}
const ApcModel& apc20() {
  static const ApcModel model{"apc20", "Akai APC20", 0x7b, 0x51, false, false, false, false, false};
  return model;
}

const ApcModel* matchApcModel(const std::string& name) {
  static const std::regex forty(R"(apc\s*40)", std::regex::icase), mk2(R"(mk\s*(ii|2))", std::regex::icase), twenty(R"(apc\s*20)", std::regex::icase);
  if (std::regex_search(name, forty) && !std::regex_search(name, mk2)) return &apc40();
  if (std::regex_search(name, twenty)) return &apc20();
  return nullptr;
}

Value apcModelJson(const ApcModel& m) {
  return Object{{"id", m.id}, {"name", m.name}, {"modelId", m.modelId}, {"shiftNote", m.shiftNote}, {"stopAll", m.stopAll}, {"knobs", m.knobs},
                {"crossfader", m.crossfader}, {"transport", m.transport}, {"bankButtons", m.bankButtons}};
}

ApcModel apcModelFrom(const Value& value) {
  ApcModel m;
  if (const Value* f = field(&value, "id"); f && f->isString()) m.id = f->asString();
  if (const Value* f = field(&value, "name"); f && f->isString()) m.name = f->asString();
  if (const Value* f = field(&value, "modelId"); f && f->isNumber()) m.modelId = static_cast<int>(f->asNumber());
  if (const Value* f = field(&value, "shiftNote"); f && f->isNumber()) m.shiftNote = static_cast<int>(f->asNumber());
  m.stopAll = truthy(field(&value, "stopAll"));
  m.knobs = truthy(field(&value, "knobs"));
  m.crossfader = truthy(field(&value, "crossfader"));
  m.transport = truthy(field(&value, "transport"));
  m.bankButtons = truthy(field(&value, "bankButtons"));
  return m;
}

Value apcConstants() {
  // Objects as [key, value] pairs: json::Object is sorted, and callers want apc.js's key order.
  auto table = [](const std::vector<std::pair<const char*, int>>& list) { Array out; for (const auto& [k, v] : list) out.push_back(Array{k, v}); return Value(out); };
  auto model = [](const ApcModel& m) {
    return Value(Array{Array{"id", m.id}, Array{"name", m.name}, Array{"modelId", m.modelId}, Array{"shiftNote", m.shiftNote}, Array{"stopAll", m.stopAll}, Array{"knobs", m.knobs},
                       Array{"crossfader", m.crossfader}, Array{"transport", m.transport}, Array{"bankButtons", m.bankButtons}});
  };
  return Object{{"MODELS", Array{Array{"apc40", model(apc40())}, Array{"apc20", model(apc20())}}},
                {"COLUMNS", kColumns}, {"ROWS", kRows}, {"STRIPS", kStrips},
                {"NOTE", table(notes())}, {"CC", table(kCc)}, {"LED", table(kLed)},
                {"IDENTITY_REQUEST", Array{0xf0, 0x7e, 0x00, 0x06, 0x01, 0xf7}}};
}

Value apcIdentityDeviceId(const ApcModel& model, const std::vector<double>& data) {
  if (data.size() > 13 && data[0] == 0xf0 && data[3] == 0x06 && data[4] == 0x02 && data[5] == 0x47 && data[6] == model.modelId) return data[13];
  return Value();
}

std::vector<double> apcIntroduction(const ApcModel& model, double mode, double deviceId) {
  return {0xf0, 0x47, double(toInt32(deviceId) & 0x7f), double(model.modelId), 0x60, 0x00, 0x04, mode, 0x08, 0x02, 0x01, 0xf7};
}

Value apcDecode(const std::vector<double>& data, const ApcModel& model) {
  const std::int32_t status = data.empty() ? 0 : toInt32(data[0]);
  const double a = at(data, 1), b = at(data, 2);
  const int kind = status & 0xf0, channel = status & 0x0f;
  if (kind == 0x90 || kind == 0x80) {
    const bool pressed = kind == 0x90 && b > 0;
    if (channel < kColumns) {
      if (a >= 0x35 && a < 0x35 + kRows) return Object{{"kind", "pad"}, {"column", channel}, {"row", a - 0x35}, {"pressed", pressed}};
      if (a == 0x34) return Object{{"kind", "clipStop"}, {"column", channel}, {"pressed", pressed}};
      if (a == 0x33) return Object{{"kind", "trackSelect"}, {"strip", channel}, {"pressed", pressed}};
      if (a == 0x32) return Object{{"kind", "activator"}, {"strip", channel}, {"pressed", pressed}};
      if (a == 0x31) return Object{{"kind", "solo"}, {"strip", channel}, {"pressed", pressed}};
      if (a == 0x30) return Object{{"kind", "arm"}, {"strip", channel}, {"pressed", pressed}};
    }
    if (channel != 0) return Value();
    if (a >= 0x52 && a < 0x52 + kRows) return Object{{"kind", "scene"}, {"row", a - 0x52}, {"pressed", pressed}};
    if (a == model.shiftNote) return Object{{"kind", "button"}, {"name", "shift"}, {"pressed", pressed}};
    if (a == 0x51 && model.stopAll) return Object{{"kind", "button"}, {"name", "stopAll"}, {"pressed", pressed}};
    if (a == std::floor(a)) {
      const auto found = globalButtons().find(static_cast<int>(a));
      if (found != globalButtons().end()) return Object{{"kind", "button"}, {"name", found->second}, {"pressed", pressed}};
    }
    return Value();
  }
  if (kind == 0xb0) {
    const double value = b / 127;
    if (a == Fader && channel < kStrips) return Object{{"kind", "fader"}, {"strip", channel}, {"value", value}};
    if (channel != 0 && !(a >= DeviceKnob && a < DeviceKnob + 8)) return Value();
    if (a == Master) return Object{{"kind", "master"}, {"value", value}};
    if (a == Crossfader && model.crossfader) return Object{{"kind", "crossfader"}, {"value", value}};
    if (a == CueLevel) return Object{{"kind", "cueLevel"}, {"delta", b < 64 ? b : b - 128}};
    if (model.knobs && a >= TrackKnob && a < TrackKnob + 8) return Object{{"kind", "trackKnob"}, {"index", a - TrackKnob}, {"value", value}};
    if (model.knobs && a >= DeviceKnob && a < DeviceKnob + 8) return Object{{"kind", "deviceKnob"}, {"index", a - DeviceKnob}, {"value", value}};
    if (a == Footswitch) return Object{{"kind", "footswitch"}, {"pressed", b > 63}};
  }
  return Value();
}

std::vector<std::pair<std::string, MidiMessage>> apcLedFrame(const ApcModel& model, const Value& view) {
  std::vector<std::pair<std::string, MidiMessage>> frame;
  auto set = [&](int status, int number, double value) {
    const std::string key = std::to_string(status) + ":" + std::to_string(number);
    for (auto& entry : frame) if (entry.first == key) { entry.second = {double(status), double(number), value}; return; }
    frame.push_back({key, {double(status), double(number), value}});
  };
  auto noteOn = [&](int channel, int number, double value) { set(0x90 | channel, number, value); };
  auto cc = [&](int channel, int number, double value) { set(0xb0 | channel, number, value); };
  auto padLed = [](const Value* state) {
    if (!state || !state->isString()) return 0;
    const std::string& s = state->asString();
    return s == "loaded" ? Amber : s == "playing" ? Green : s == "queued" ? GreenBlink : s == "missing" ? Red : 0;
  };
  const Value* pads = field(&view, "pads");
  const Value* columns = field(&view, "columns");
  const Value* strips = field(&view, "strips");
  const Value* rows = field(&view, "rows");
  for (int column = 0; column < kColumns; ++column) {
    for (int row = 0; row < kRows; ++row) noteOn(column, 0x35 + row, padLed(index(index(pads, row), column)));
    const Value* state = index(columns, column);
    const std::string s = state && state->isString() ? state->asString() : "";
    noteOn(column, 0x34, s == "live" ? Blink : s == "loaded" ? On : Off);
    const Value* strip = index(strips, column);
    if (!truthy(strip)) strip = nullptr;
    noteOn(column, 0x33, truthy(field(strip, "selected")) ? On : Off);
    noteOn(column, 0x32, truthy(field(strip, "exists")) && truthy(field(strip, "active")) ? On : Off);
    noteOn(column, 0x31, truthy(field(strip, "solo")) ? On : Off);
    const Value* bus = field(strip, "bus");
    const std::string busName = bus && bus->isString() ? bus->asString() : "";
    noteOn(column, 0x30, busName == "a" ? On : busName == "b" ? Blink : Off);
  }
  for (int row = 0; row < kRows; ++row) noteOn(0, 0x52 + row, truthy(field(index(rows, row), "playing")) ? On : Off);
  noteOn(0, note("master"), Off);
  if (model.transport) {
    const bool playing = truthy(field(&view, "playing"));
    noteOn(0, note("play"), playing ? On : Off);
    noteOn(0, note("stop"), playing ? Off : On);
    noteOn(0, note("record"), truthy(field(&view, "recording")) ? On : Off);
    noteOn(0, note("overdub"), truthy(field(&view, "blackout")) ? Blink : Off);
    noteOn(0, note("clipTrack"), truthy(field(&view, "deviceLayer")) ? On : Off);
    const int decks[] = {note("pan"), note("sendA"), note("sendB"), note("sendC")};
    for (int i = 0; i < 4; ++i) noteOn(0, decks[i], truthy(index(field(&view, "decks"), i)) ? On : Off);
  }
  if (model.knobs) {
    // Math.round((ring ?? 0) * 127); a value that is not a number becomes NaN.
    auto ring = [&](const char* key, int i) {
      const Value* v = index(field(&view, key), i);
      if (nullish(v)) return 0.0;
      if (v->isNumber()) return jsRound(v->asNumber() * 127);
      if (v->isBool()) return v->asBool() ? 127.0 : 0.0;
      return static_cast<double>(NAN);
    };
    for (int i = 0; i < 8; ++i) {
      cc(0, TrackKnob + i, ring("trackRings", i));
      cc(0, DeviceKnob + i, ring("deviceRings", i));
    }
  }
  return frame;
}

std::vector<MidiMessage> apcRingSetup(const ApcModel& model) {
  std::vector<MidiMessage> messages;
  if (!model.knobs) return messages;
  for (int i = 0; i < 8; ++i) {
    messages.push_back({0xb0, double(TrackRing + i), 1});
    messages.push_back({0xb0, double(DeviceRing + i), 1});
  }
  return messages;
}

}  // namespace prism::logic
