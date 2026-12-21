// Shortcuts (a port of the matching half of reference/ui/shortcuts.js): keyboard,
// MIDI, OSC and DMX entries of project.shortcuts drive a parameter path
// (toggle, momentary, set/trigger, relative or value modes, min/max, invert)
// or an action path. handleKey changes the project and says which values it
// wrote (for project.patch) and which actions to run.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "protocol/json.h"

namespace prism::logic {

struct ShortcutWrite { std::string patchPath; json::Value value; };
struct ShortcutAction { std::string path; bool pressed = false; std::string inputId; };
struct ShortcutOutcome {
  bool handled = false;
  std::vector<ShortcutWrite> writes;
  std::vector<ShortcutAction> actions;
};

// A MIDI message as a shortcut input: note (on/off), cc or pitch bend.
struct MidiInput {
  std::string type;  // "note", "cc", "pitch"
  int channel = 0, number = 0;
  double value = 0;  // 0..1
  bool pressed = true;
  int raw = 0;  // the last data byte (relative encoders)
};
// handleMidi()'s reading of one message; nullopt for everything else.
std::optional<MidiInput> parseMidi(const std::vector<std::uint8_t>& data);
// "Note 36 · ch 1", "CC 7 · ch 2 · APC40", "Pitch · ch 1" (describeInput).
std::string describeMidi(const json::Value& input);

// MIDI clock (_clock): 24 pulses per quarter note -> BPM averaged over 2 beats.
class MidiClock {
 public:
  bool enabled = false;
  // A clock (0xF8), start (0xFA) or stop (0xFC) byte at time nowMs. Returns a
  // tempo once 49 ticks are in (20..300 BPM, to 0.1); started is set on 0xFA.
  std::optional<double> handle(std::uint8_t status, double nowMs, bool* started = nullptr);

 private:
  std::vector<double> ticks_;
};

// The selection, for shortcuts with targetMode "selected".
struct ShortcutSelection { std::string layerId, clipId, groupId; };

class ShortcutEngine {
 public:
  // code: a KeyboardEvent.code ("KeyA", "Digit1", "Space", "ArrowUp", ...).
  ShortcutOutcome handleKey(json::Value& project, const std::string& code, bool shift, bool ctrl, bool alt, bool down, bool repeat,
                            const ShortcutSelection& selection, const std::string& now);
  // MIDI (handleMidi without the clock, SysEx and controller hooks): handled
  // is true when a learned shortcut matched the message (others may belong to
  // a built-in controller mapping).
  ShortcutOutcome handleMidi(json::Value& project, const std::vector<std::uint8_t>& data, const std::string& device, const ShortcutSelection& selection);
  // syncFeedback(): note/cc messages echoing current values to shortcuts with
  // feedback on, only when the value changed since last sent. actionState
  // answers for action targets.
  struct Feedback { std::string device; std::vector<std::uint8_t> bytes; };
  std::vector<Feedback> feedback(json::Value& project, const ShortcutSelection& selection, const std::function<bool(const std::string&)>& actionState = {});
  // The same for OSC shortcuts: { address, args: [0..1] }, at most 256 at once
  // (sendOSCFeedback in the Electron app's app.js). forgetOsc: send every value again.
  std::vector<json::Value> oscFeedback(json::Value& project, const ShortcutSelection& selection, const std::function<bool(const std::string&)>& actionState = {});
  void forgetOsc() { oscSent_.clear(); }
  // OSC: shortcuts whose input.address is `address`; the first argument (clamped
  // to 0..1) is the value, 1 without a number.
  ShortcutOutcome handleOsc(json::Value& project, const std::string& address, const json::Value& args, const ShortcutSelection& selection);
  // DMX: a universe's channels (512 bytes or fewer); a channel that did not
  // change since the last frame of its universe is skipped.
  ShortcutOutcome handleDmx(json::Value& project, int universe, const std::vector<std::uint8_t>& data, const ShortcutSelection& selection);
  // Applies a normalized value (0..1) to one shortcut's target.
  void execute(json::Value& project, const json::Value& shortcut, double normalized, bool pressed, const std::string& inputId,
               const ShortcutSelection& selection, ShortcutOutcome& out);

 private:
  std::map<std::string, std::string> held_;  // shortcut id -> input id of the key down
  std::map<int, std::vector<std::uint8_t>> dmxLast_;
  // The value of a shortcut's target, 0..1, or nothing for colors, points and text.
  static std::optional<double> current(json::Value& project, const json::Value& shortcut, const ShortcutSelection& selection, const std::function<bool(const std::string&)>& actionState);
  std::map<std::string, double> oscSent_;
  std::map<std::string, int> feedbackSent_;  // shortcut id -> last byte
};

// "Shift+C", "Ctrl+Alt+Space", ...
std::string describeKey(const json::Value& input);
// The default mode for a target: actions trigger, bools toggle, others set a value.
std::string defaultShortcutMode(json::Value& project, const std::string& target);

}  // namespace prism::logic
