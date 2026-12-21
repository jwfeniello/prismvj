// Track triggers (docs/cpp-port-plan.md, milestone 2B): a port of
// reference/track-triggers.js. "When this song plays on a CDJ, play this clip in
// sync": matching by title and artist (or rekordbox track id), choosing the
// player to follow, and the clip position for a track playhead.
#pragma once

#include <optional>
#include <string>

#include "protocol/json.h"

namespace prism::logic {

constexpr int kTriggerLimit = 256;
json::Value normalizeTrackTriggers(const json::Value& value);
bool triggerMatches(const json::Value& trigger, const json::Value& player);
// The index (into `players`) of the player a trigger follows, and whether it is live.
std::optional<std::pair<std::size_t, bool>> playerFor(const json::Value& trigger, const json::Value& players, bool requireOnAir);
double clipPosition(const json::Value& trigger, const json::Value& player, const json::Value& clip, double elapsed);
std::string trackLabel(const json::Value& trigger);

}  // namespace prism::logic
