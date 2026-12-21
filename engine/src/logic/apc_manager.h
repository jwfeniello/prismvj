// Native MIDI controller support: a port of reference/controllers/manager.js
// (docs/cpp-port-plan.md, milestone 2C). Finds connected APC40/APC20
// controllers, puts them in host mode, maps their controls onto PrismVJ
// actions and keeps their LEDs mirroring the clip bank. Everything it reads
// from or does to the app goes through ApcHost.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "logic/apc.h"
#include "protocol/json.h"

namespace prism::logic {

struct MidiPortInfo {
  int uid = -1;  // stable per port object
  std::string name, id;
  bool hasName = false;
  bool live = true;
};

class ApcHost {
 public:
  virtual ~ApcHost() = default;
  virtual const json::Value& project() = 0;
  virtual json::Value clipsOf(const json::Value& layer) = 0;         // [clip | null]
  virtual json::Value layerState(const std::string& layerId) = 0;    // { clipId, pendingClipId } or null
  virtual json::Value selection() = 0;                               // { layerId, clipId }
  virtual json::Value findClip(const json::Value& clipId) = 0;       // clip or null
  virtual bool recording() = 0;
  virtual bool isEnabled(const std::string& modelId) = 0;
  virtual void action(const std::string& name, json::Array args) = 0;
  virtual void devicesChanged() {}
  // False when the port refused the message (SysEx not allowed, port gone).
  virtual bool send(int outputUid, const std::vector<double>& message) = 0;
  virtual std::string nowText() = 0;  // performance.now() as JavaScript prints it, for hold ids
};

struct ApcDevice {
  struct Hold { json::Value clipId; bool hasClip = false; std::string inputId; };
  std::string key, name;
  ApcModel model;
  int inputUid = -1, outputUid = -1;
  int rowOffset = 0, columnOffset = 0;
  bool shift = false, deviceLayer = false, ready = false, hostMode = false;
  json::Value deviceId;  // null until the identity reply
  std::map<std::string, double> sent;
  std::map<std::string, Hold> holds;
};

class ApcManager {
 public:
  explicit ApcManager(ApcHost& host) : host_(host) {}
  void scan(const std::vector<MidiPortInfo>& inputs, const std::vector<MidiPortInfo>& outputs);
  void setEnabled(const std::string& modelId, bool enabled);
  bool handle(const std::vector<double>& data, const std::string& inputName);
  void scroll(ApcDevice& device, double rows, double columns);
  json::Value view(const ApcDevice& device);
  void sync();
  void blank(ApcDevice* device = nullptr);
  json::Value window(const ApcDevice& device);
  json::Value status();
  ApcDevice* find(const std::string& key);
  const std::vector<std::unique_ptr<ApcDevice>>& devices() const { return devices_; }

  // What a send changes, so a host that learns of a refusal later can undo it.
  struct SendEffect { std::string device; enum Kind { None, HostMode, Sent } kind = None; std::string key; std::optional<double> previous; };
  const SendEffect& lastEffect() const { return effect_; }
  void undo(const SendEffect& effect);

 private:
  void introduce(ApcDevice& device);
  void enterHostMode(ApcDevice& device, double deviceId);
  bool send(ApcDevice& device, const std::vector<double>& message, SendEffect effect);
  bool send(ApcDevice& device, const std::vector<double>& message) { return send(device, message, SendEffect()); }
  void dispatch(ApcDevice& device, const json::Value& event);
  void button(ApcDevice& device, const std::string& name, bool pressed);
  const json::Value* layerForRow(const ApcDevice& device, double row);
  const json::Value* stripLayer(double strip);

  ApcHost& host_;
  std::vector<std::unique_ptr<ApcDevice>> devices_;  // insertion order, as a Map
  SendEffect effect_;
};

}  // namespace prism::logic
