// What CDJs do to the composition (followProLink in the Electron app's app.js): the tempo
// and beat of the master player, and track triggers: "when this song plays,
// play this clip in sync". Player states arrive about 20 times a second;
// between them the playheads run on.
#pragma once

#include <map>
#include <string>

#include "project_state.h"

namespace prism::ui {

class ProLinkFollow {
 public:
  explicit ProLinkFollow(ProjectState& state) : state_(state) {}
  bool tempo = true;           // follow the master's tempo and beat
  bool requireOnAir = false;   // triggers wait for the mixer's channel

  void setSnapshot(const json::Value& snapshot, double now);  // prolink.state
  void beat(const json::Value& beat, double now);             // prolink.beat
  // Every frame, after the transport has moved to `now`.
  void update(double now);
  // Off the network, or a trigger removed: its layer runs by itself again.
  void stop();
  void drop(const std::string& triggerId);
  // The layer a clip is in ("" when it is gone).
  static std::string layerOf(const ProjectState& state, const std::string& clipId);

 private:
  struct Live { std::string key, layerId; };  // key: the player and its track
  ProjectState& state_;
  json::Value players_;
  bool running_ = false;
  double at_ = 0;
  std::map<std::string, Live> live_;  // trigger id -> what it follows
};

}  // namespace prism::ui
