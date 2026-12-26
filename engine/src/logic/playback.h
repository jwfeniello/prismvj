// Clips go on playing between two transport.frame messages: the interface says
// where they are and how they move, the engine works out where that is at the
// time of each of its frames. Without it a movie steps with the timer of the
// interface, which never matches the frames, and stands still when that waits.
#pragma once

#include "protocol/json.h"

namespace prism::logic {

// The voices of a transport.frame `seconds` later. Only voices with a "play"
// object (Transport::describe) move; the others come back as they are.
json::Value advanceVoices(const json::Value& voices, double seconds);

}  // namespace prism::logic
