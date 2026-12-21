// Akai APC40 (first generation) and APC20 host-mode protocol: a port of
// reference/controllers/apc.js (docs/cpp-port-plan.md, milestone 2C). Model
// matching, the identity request and Ableton Live introduction, incoming MIDI
// to control events, and the LED picture for a view of PrismVJ's state.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "protocol/json.h"

namespace prism::logic {

struct ApcModel {
  std::string id, name;
  int modelId = 0, shiftNote = 0;
  bool stopAll = false, knobs = false, crossfader = false, transport = false, bankButtons = false;
};

const ApcModel& apc40();
const ApcModel& apc20();
// Port names: "Akai APC40", "APC40", "2- APC20"; the APC40 mkII is not matched.
const ApcModel* matchApcModel(const std::string& name);
// MODELS, COLUMNS, ROWS, STRIPS, NOTE, CC, LED, IDENTITY_REQUEST; objects as
// [key, value] pairs in apc.js order.
json::Value apcConstants();
json::Value apcModelJson(const ApcModel& model);
ApcModel apcModelFrom(const json::Value& value);  // fields of a model object

// Device id from an identity reply for this model, or null.
json::Value apcIdentityDeviceId(const ApcModel& model, const std::vector<double>& data);
std::vector<double> apcIntroduction(const ApcModel& model, double mode = 0x41, double deviceId = 0x7f);
// One incoming MIDI message -> a control event ({ kind, ... }) or null.
json::Value apcDecode(const std::vector<double>& data, const ApcModel& model);

using MidiMessage = std::array<double, 3>;
// The LED picture as ("status:number", message), in the order apc.js builds it.
std::vector<std::pair<std::string, MidiMessage>> apcLedFrame(const ApcModel& model, const json::Value& view);
std::vector<MidiMessage> apcRingSetup(const ApcModel& model);

}  // namespace prism::logic
