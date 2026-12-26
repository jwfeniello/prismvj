// The clip transport (docs/cpp-port-plan.md, milestone 2A): a port of
// Transport in reference/model.js. Quantized triggering, all loop modes, BeatLoopr,
// cue points, transitions, autopilot, piano voices and release identities,
// clip routing (own / selected / free layers), group and external speeds,
// global direction and Link beat sync.
//
// The transport keeps its own playback state between calls and reads the
// project each call, like the JavaScript one re-reads this.project in _sync().
// Methods take a project document it may change in place (layer.activeClipId,
// a clip's paused/direction/random/loop/cues/beatLoop, project.directionPin),
// as the JavaScript transport changes the live project.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "protocol/json.h"

namespace prism::logic {

class Transport {
 public:
  // Call before each method with the current project. `replaced`: a
  // different project object than last time (the state is reset).
  void bind(json::Value& project, bool replaced);

  json::Value tick(double now);  // frames
  // Adds to tick()'s frames how each voice goes on by itself (advanceVoices):
  // "play": { "length" of the clip in seconds, "from" and "to" (0 to 1),
  // "end": "loop", "bounce", "stop" or "hold", "fade" of its transition }.
  void describe(json::Value& frames);
  json::Value triggerRouted(const std::string& sourceLayerId, const std::string& clipId, double now, const json::Value& options);
  std::string setGlobalDirection(const std::string& mode, bool pin);  // throws std::out_of_range
  bool stop(const std::string& layerId);
  bool release(const std::string& layerId, const std::string& clipId, const json::Value* inputId);
  bool seek(const std::string& layerId, double normalized);
  bool cue(const std::string& layerId, const json::Value& index);
  bool setCue(const std::string& layerId, const json::Value& index);
  double syncBeat(double beat, const json::Value* quantum, double now);
  void setExternalRate(const std::string& layerId, std::optional<double> rate);
  void resync(double now);
  json::Value getState(const std::string& layerId);
  double beat() const { return beat_; }

 private:
  struct State {
    std::string clipId;
    json::Value* clip = nullptr;  // into the bound project
    double position = 0;
    double direction = 1;
    json::Value directionInput;
    double randomPhase = 0, travel = 0;
    std::optional<double> randomStep;
    bool completed = false;
    std::uint32_t seed = 0;
    struct Window { std::string key; double lo, hi; bool looping; };
    std::optional<Window> beatLoopWindow;
    std::string sourceLayerId, originLayerId, voiceId, layerId, target, triggerStyle;
    json::Value inputId;  // string or null
  };
  struct Pending {
    std::string clipId;
    json::Value* clip = nullptr;
    double beat = 0;
    std::string sourceLayerId, originLayerId, target, triggerStyle, voiceId;
    json::Value inputId;
  };
  struct Entry {
    std::string layerId;
    json::Value* layer = nullptr;
    std::shared_ptr<State> current, outgoing;
    std::optional<Pending> pending;
    double elapsed = 0, fade = 0;
    int sequence = 0, transitionSequence = 0;
    std::string transitionMode = "normal";
  };
  struct Memory { double position, direction, randomPhase, travel; };
  struct Request {
    std::string sourceLayerId, originLayerId, target, triggerStyle;
    json::Value inputId;
  };

  void sync();
  void remember(const State& state);
  void activate(Entry& entry, json::Value* clip, const Request& request);
  void request(Entry& entry, json::Value* clip, double beat, const Request& request);
  void applyDirection(json::Value& clip, const std::string& mode);
  double rate(const State& state) const;
  double direction(State& state);
  State::Window bounds(State& state);
  void advanceState(State* state, double seconds, bool forceLoop);
  std::string autoMode(const Entry& entry) const;
  json::Value* nextClip(Entry& entry, const std::string& mode);
  void advanceLayer(Entry& entry, double seconds, double beat);
  Entry* entry(const std::string& layerId);

  json::Value* project_ = nullptr;
  std::vector<std::string> order_;  // entries in insertion order (Map iteration)
  std::map<std::string, Entry> entries_;
  std::map<std::string, Memory> memory_;
  std::optional<double> lastTime_;
  double beat_ = 0;
  struct Source { json::Value* clip; json::Value* layer; };
  std::map<std::string, Source> clips_;
  std::map<std::string, double> speeds_;
  std::map<std::string, double> externalRates_;
};

}  // namespace prism::logic
