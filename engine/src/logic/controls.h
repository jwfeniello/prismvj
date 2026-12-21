// The Resolume OSC address tree (docs/cpp-port-plan.md, milestone 2C): a port
// of applyOSC in reference/controls.js. It changes the project in place and returns
// the actions the JavaScript version performs through its context (trigger,
// select, stop, release, seek), in order, for the caller to run.
#pragma once

#include "protocol/json.h"

namespace prism::logic {

// context: { transport: bool, callbacks: { triggerClip, triggerColumn,
// selectLayer, selectClip, stopLayer, releaseClip }, states: { <layerId>:
// transport.getState() } }. Returns { handled, actions: [[kind, ...]] }.
json::Value applyOSC(json::Value& project, const json::Value& message, const json::Value& context);

}  // namespace prism::logic
