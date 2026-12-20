#include "logic/shortcuts.h"

#include <algorithm>
#include <cmath>

#include "logic/animation.h"
#include "logic/params.h"

namespace prism::logic {

namespace {
using json::Value;

std::string text(const Value* v) { return v && v->isString() ? v->asString() : std::string(); }
bool flag(const Value* v) { return v && v->isBool() && v->asBool(); }
double number(const Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }

// Shortcut Target "Selected": the path's layer, clip or group becomes the selected one.
std::string retarget(const std::string& path, const ShortcutSelection& selection) {
  std::vector<std::string> parts;
  for (std::size_t start = 0;;) {
    const std::size_t end = path.find('/', start);
    parts.push_back(path.substr(start, end == std::string::npos ? std::string::npos : end - start));
    if (end == std::string::npos) break;
    start = end + 1;
  }
  const bool action = parts[0] == "action";
  const std::size_t at = action ? 2 : 1;
  const std::string scope = action && parts.size() > 1 ? parts[1] : parts[0];
  const std::string id = scope == "layer" ? selection.layerId : scope == "clip" ? selection.clipId : scope == "group" ? selection.groupId : std::string();
  if (id.empty() || parts.size() <= at) return {};
  parts[at] = id;
  std::string out = parts[0];
  for (std::size_t i = 1; i < parts.size(); ++i) out += "/" + parts[i];
  return out;
}
}  // namespace

std::string describeKey(const Value& input) {
  std::string out;
  if (flag(input.find("ctrl"))) out += "Ctrl+";
  if (flag(input.find("alt"))) out += "Alt+";
  if (flag(input.find("shift"))) out += "Shift+";
  std::string code = text(input.find("code"));
  for (const char* prefix : {"Key", "Digit"})
    if (code.rfind(prefix, 0) == 0) { code = code.substr(std::string(prefix).size()); break; }
  return out + code;
}

std::string defaultShortcutMode(Value& project, const std::string& target) {
  if (target.rfind("action/", 0) == 0) return "trigger";
  const auto resolved = resolvePath(project, target);
  return resolved && text(resolved->param.find("type")) == "bool" ? "toggle" : "value";
}

void ShortcutEngine::execute(Value& project, const Value& shortcut, double normalized, bool pressed, const std::string& inputId,
                             const ShortcutSelection& selection, ShortcutOutcome& out) {
  const Value* enabled = shortcut.find("enabled");
  if (enabled && enabled->isBool() && !enabled->asBool()) return;
  std::string path = text(shortcut.find("target"));
  if (text(shortcut.find("targetMode")) == "selected") {
    const std::string moved = retarget(path, selection);
    if (!moved.empty()) path = moved;
  }
  const std::string mode = text(shortcut.find("mode"));
  const double value = flag(shortcut.find("invert")) ? 1 - normalized : normalized;
  if (path.rfind("action/", 0) == 0) {
    if (mode == "momentary" || mode == "trigger" || mode == "toggle") out.actions.push_back({path, pressed, inputId});
    else if (pressed) out.actions.push_back({path, true, inputId});
    return;
  }
  const auto target = resolvePath(project, path);
  if (!target) return;
  const std::string type = text(target->param.find("type"));
  if (type == "color" || type == "point" || type == "text") return;
  const double current = normalizedValue(target->param, readOwner(target->scope, *target->owner, target->key));
  const double min = number(shortcut.find("min"), 0), max = number(shortcut.find("max"), 1);
  double next = current;
  if (mode == "toggle") {
    if (!pressed) return;
    next = current > (min + max) / 2 ? min : max;
  } else if (mode == "momentary") {
    next = pressed ? max : min;
  } else if (mode == "set" || mode == "trigger") {
    if (!pressed) return;
    next = number(shortcut.find("value"), 1);
  } else if (mode == "relative") {
    next = std::clamp(current + value, 0.0, 1.0);
  } else {
    next = min + (max - min) * value;
  }
  const Value written = denormalizedValue(target->param, next);
  writeOwner(target->scope, *target->owner, target->key, written);
  out.writes.push_back({target->valuePatchPath, written});
}

std::optional<MidiInput> parseMidi(const std::vector<std::uint8_t>& data) {
  if (data.empty()) return std::nullopt;
  const int status = data[0], a = data.size() > 1 ? data[1] : 0, b = data.size() > 2 ? data[2] : 0;
  const int kind = status & 0xf0;
  if (status >= 0xf0) return std::nullopt;  // system messages: clock, SysEx
  MidiInput input;
  input.channel = status & 15;
  input.number = a;
  input.raw = b;
  if (kind == 0x90 || kind == 0x80) {
    input.type = "note";
    input.value = kind == 0x90 ? b / 127.0 : 0;
    input.pressed = kind == 0x90 && b > 0;
  } else if (kind == 0xb0) {
    input.type = "cc";
    input.value = b / 127.0;
    input.pressed = b > 0;
  } else if (kind == 0xe0) {
    input.type = "pitch";
    input.number = 0;
    input.value = ((b << 7) | a) / 16383.0;
  } else {
    return std::nullopt;
  }
  return input;
}

std::string describeMidi(const Value& input) {
  const std::string type = text(input.find("type"));
  std::string out = type == "note" ? "Note" : type == "pitch" ? "Pitch" : "CC";
  out += " ";
  if (type != "pitch") out += std::to_string(static_cast<int>(number(input.find("number"), 0)));
  out += " · ch " + std::to_string(static_cast<int>(number(input.find("channel"), 0)) + 1);
  if (const std::string device = text(input.find("device")); !device.empty()) out += " · " + device;
  return out;
}

std::optional<double> MidiClock::handle(std::uint8_t status, double nowMs, bool* started) {
  if (!enabled) return std::nullopt;
  if (status == 0xfa) { ticks_.clear(); if (started) *started = true; return std::nullopt; }
  if (status == 0xfc) { ticks_.clear(); return std::nullopt; }
  if (status != 0xf8) return std::nullopt;
  ticks_.push_back(nowMs);
  if (ticks_.size() > 49) ticks_.erase(ticks_.begin());
  if (ticks_.size() == 49) {
    const double bpm = 60000 / ((nowMs - ticks_[0]) / 2);
    if (bpm >= 20 && bpm <= 300) return std::floor(bpm * 10 + 0.5) / 10;
  }
  return std::nullopt;
}

ShortcutOutcome ShortcutEngine::handleMidi(Value& project, const std::vector<std::uint8_t>& data, const std::string& device, const ShortcutSelection& selection) {
  ShortcutOutcome out;
  const std::optional<MidiInput> message = parseMidi(data);
  const Value* list = project.find("shortcuts");
  if (!message || !list || !list->isArray()) return out;
  const json::Array shortcuts = list->asArray();
  const auto matches = [&](const Value& shortcut) {
    const Value* input = shortcut.find("input");
    if (text(shortcut.find("source")) != "midi" || !input) return false;
    if (text(input->find("type")) != message->type || number(input->find("channel"), -1) != message->channel) return false;
    if (message->type != "pitch" && number(input->find("number"), -1) != message->number) return false;
    const std::string wanted = text(input->find("device"));
    return wanted.empty() || wanted == device;
  };
  for (const Value& shortcut : shortcuts) {
    if (!matches(shortcut)) continue;
    out.handled = true;
    const std::string mode = text(shortcut.find("mode"));
    if (mode == "relative") {
      // Two's complement encoders: 1..63 up, 65..127 down.
      const int step = message->raw < 64 ? message->raw : message->raw - 128;
      execute(project, shortcut, step / 127.0, true, "", selection, out);
      continue;
    }
    if (message->type == "note" && mode == "value") {
      if (message->pressed) execute(project, shortcut, message->value, true, "", selection, out);
      continue;
    }
    const std::string inputId = "midi:" + device + ":" + std::to_string(message->channel) + ":" + std::to_string(message->number);
    execute(project, shortcut, message->value, message->type == "note" ? message->pressed : message->value > 0.5 || mode == "value", inputId, selection, out);
  }
  return out;
}

std::optional<double> ShortcutEngine::current(Value& project, const Value& shortcut, const ShortcutSelection& selection, const std::function<bool(const std::string&)>& actionState) {
  std::string path = text(shortcut.find("target"));
  if (text(shortcut.find("targetMode")) == "selected") {
    const std::string moved = retarget(path, selection);
    if (!moved.empty()) path = moved;
  }
  if (path.rfind("action/", 0) == 0) return actionState && actionState(path) ? 1 : 0;
  const auto target = resolvePath(project, path);
  if (!target) return std::nullopt;
  const std::string type = text(target->param.find("type"));
  if (type == "color" || type == "point" || type == "text") return std::nullopt;
  return normalizedValue(target->param, readOwner(target->scope, *target->owner, target->key));
}

std::vector<Value> ShortcutEngine::oscFeedback(Value& project, const ShortcutSelection& selection, const std::function<bool(const std::string&)>& actionState) {
  std::vector<Value> out;
  const Value* list = project.find("shortcuts");
  if (!list || !list->isArray()) return out;
  const json::Array shortcuts = list->asArray();
  for (const Value& shortcut : shortcuts) {
    const Value* input = shortcut.find("input");
    if (out.size() == 256) break;  // the rest with the next ones
    if (text(shortcut.find("source")) != "osc" || !flag(shortcut.find("feedback")) || !input || text(input->find("address")).empty()) continue;
    const auto normalized = current(project, shortcut, selection, actionState);
    if (!normalized) continue;
    const double value = std::floor(*normalized * 1000 + 0.5) / 1000;
    const std::string id = text(shortcut.find("id"));
    if (const auto sent = oscSent_.find(id); sent != oscSent_.end() && sent->second == value) continue;
    oscSent_[id] = value;
    out.push_back(json::Object{{"address", text(input->find("address"))}, {"args", json::Array{value}}});
  }
  return out;
}

std::vector<ShortcutEngine::Feedback> ShortcutEngine::feedback(Value& project, const ShortcutSelection& selection, const std::function<bool(const std::string&)>& actionState) {
  std::vector<Feedback> out;
  const Value* list = project.find("shortcuts");
  if (!list || !list->isArray()) return out;
  const json::Array shortcuts = list->asArray();
  for (const Value& shortcut : shortcuts) {
    const Value* input = shortcut.find("input");
    if (text(shortcut.find("source")) != "midi" || !flag(shortcut.find("feedback")) || !input || text(input->find("type")) == "pitch") continue;
    const auto value = current(project, shortcut, selection, actionState);
    if (!value) continue;
    const double normalized = *value;
    const int byte = static_cast<int>(std::floor((flag(shortcut.find("invert")) ? 1 - normalized : normalized) * 127 + 0.5));
    const std::string id = text(shortcut.find("id"));
    if (const auto sent = feedbackSent_.find(id); sent != feedbackSent_.end() && sent->second == byte) continue;
    feedbackSent_[id] = byte;
    const int status = (text(input->find("type")) == "note" ? 0x90 : 0xb0) | (static_cast<int>(number(input->find("channel"), 0)) & 15);
    out.push_back({text(input->find("device")), {static_cast<std::uint8_t>(status), static_cast<std::uint8_t>(static_cast<int>(number(input->find("number"), 0)) & 127), static_cast<std::uint8_t>(byte)}});
  }
  return out;
}

ShortcutOutcome ShortcutEngine::handleOsc(Value& project, const std::string& address, const Value& args, const ShortcutSelection& selection) {
  ShortcutOutcome out;
  const Value* list = project.find("shortcuts");
  if (!list || !list->isArray()) return out;
  const Value* first = args.isArray() && !args.asArray().empty() ? &args.asArray()[0] : nullptr;
  const double value = first && first->isNumber() ? std::clamp(first->asNumber(), 0.0, 1.0) : 1;
  const json::Array shortcuts = list->asArray();
  for (const Value& shortcut : shortcuts) {
    const Value* input = shortcut.find("input");
    if (text(shortcut.find("source")) != "osc" || !input || text(input->find("address")) != address) continue;
    execute(project, shortcut, value, value > 0, "osc:" + address, selection, out);
    out.handled = true;
  }
  return out;
}

ShortcutOutcome ShortcutEngine::handleDmx(Value& project, int universe, const std::vector<std::uint8_t>& data, const ShortcutSelection& selection) {
  ShortcutOutcome out;
  const auto known = dmxLast_.find(universe);
  const std::vector<std::uint8_t> previous = known != dmxLast_.end() ? known->second : std::vector<std::uint8_t>();
  const bool first = known == dmxLast_.end();
  dmxLast_[universe] = data;
  const Value* list = project.find("shortcuts");
  if (!list || !list->isArray()) return out;
  const json::Array shortcuts = list->asArray();
  for (const Value& shortcut : shortcuts) {
    const Value* input = shortcut.find("input");
    if (text(shortcut.find("source")) != "dmx" || !input || number(input->find("universe"), -1) != universe) continue;
    const int index = static_cast<int>(number(input->find("dmxChannel"), 1)) - 1;
    const int value = index >= 0 && index < static_cast<int>(data.size()) ? data[static_cast<std::size_t>(index)] : 0;
    if (!first) {
      const int before = index >= 0 && index < static_cast<int>(previous.size()) ? previous[static_cast<std::size_t>(index)] : -1;
      if (before == value) continue;
    }
    execute(project, shortcut, value / 255.0, value >= 128, "dmx:" + std::to_string(universe) + ":" + std::to_string(index), selection, out);
  }
  out.handled = true;
  return out;
}

ShortcutOutcome ShortcutEngine::handleKey(Value& project, const std::string& code, bool shift, bool ctrl, bool alt, bool down, bool repeat,
                                          const ShortcutSelection& selection, const std::string& now) {
  ShortcutOutcome out;
  const Value* list = project.find("shortcuts");
  if (!list || !list->isArray()) return out;
  // A copy: executing can write into the project (not the list, but stay safe).
  const json::Array shortcuts = list->asArray();
  if (repeat) {
    out.handled = std::any_of(shortcuts.begin(), shortcuts.end(), [&](const Value& item) {
      return text(item.find("source")) == "key" && item.find("input") && text(item.find("input")->find("code")) == code;
    });
    return out;
  }
  for (const Value& shortcut : shortcuts) {
    const Value* input = shortcut.find("input");
    if (text(shortcut.find("source")) != "key" || !input || text(input->find("code")) != code) continue;
    if (down && (flag(input->find("shift")) != shift || flag(input->find("ctrl")) != ctrl || flag(input->find("alt")) != alt)) continue;
    const std::string id = text(shortcut.find("id"));
    if (!down && !held_.count(id)) continue;
    std::string inputId;
    if (down) {
      inputId = "key:" + code + ":" + now;
      held_[id] = inputId;
    } else {
      inputId = held_[id];
      held_.erase(id);
    }
    execute(project, shortcut, down ? 1 : 0, down, inputId, selection, out);
    out.handled = true;
  }
  return out;
}

}  // namespace prism::logic
