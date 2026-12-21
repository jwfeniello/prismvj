// Pro DJ Link client (docs/cpp-port-plan.md, milestone 2B): a port of the
// ProLink class and queryTrack in reference/node/prolink.cjs. ProLinkState is the
// logic (devices, players, playhead estimates, our announcements, track
// lookups to make) with the clock and the network interfaces passed in;
// queryTrack reads a track from a player's database server; ProLinkClient
// runs both on UDP sockets with the announce timer.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "logic/prolink.h"
#include "platform/task_threads.h"
#include "protocol/json.h"

namespace prism::logic {

class ProLinkState {
 public:
  // What the JavaScript client emits or does, in order.
  struct Event {
    enum Kind { State, Beat, Warning, Lookup, Announce } kind = State;
    json::Value body;  // snapshot, beat, { message }, lookup request, { address }
    Bytes packet;      // Announce: our announce packet
  };
  using Events = std::vector<Event>;

  // { number = 5, name = "PrismVJ", ports: { announce, beat, status, db }, lookups = true }.
  // Throws std::out_of_range (RangeError) for a bad device number.
  explicit ProLinkState(const json::Value& options);

  void setRunning(bool running) { running_ = running; }
  void setSending(bool sending) { sending_ = sending; }  // an announce socket exists
  void reset();  // stop(): forget devices, players and the interface

  // interfaces: Object.entries(os.networkInterfaces()), read only when needed.
  Events tick(double now, const std::function<json::Value()>& interfaces);
  Events announce(const std::uint8_t* data, std::size_t length, const std::string& remote, double now, const std::function<json::Value()>& interfaces);
  Events status(const std::uint8_t* data, std::size_t length, double now);
  Events beat(const std::uint8_t* data, std::size_t length, double now);
  // A lookup request finished: track, or null with an error message.
  Events lookupDone(const std::string& key, const json::Value& track, const std::string& error, double now);
  json::Value snapshot(double now) const;

  int number() const { return number_; }
  const json::Value& ports() const { return ports_; }

 private:
  struct Device { int number = 0; std::string name, type, ip; json::Value mac; double seen = 0; };
  struct Player {
    int number = 0;
    std::string name, playState = "empty";
    double trackId = 0, trackDevice = 0, trackSlot = 0, trackType = 0;
    bool playing = false, onAir = false, master = false, sync = false;
    json::Value trackBpm, beat, length;  // null or a number
    double pitch = 0, beatInBar = 0, position = 0, positionAt = 0, precise = 0;
  };
  struct Track { json::Value track; double at = 0; std::optional<std::string> error; };

  Device* device(int number);
  const Device* device(int number) const;
  Player& player(int number, const std::string& name, double now);
  std::string trackKey(const Player& player) const;
  void tickInto(Events& out, double now, const std::function<json::Value()>& interfaces);
  void lookup(Events& out, const Player& player, double now);

  int number_ = 5;
  std::string name_ = "PrismVJ";
  json::Value ports_;
  bool lookups_ = true, running_ = false, sending_ = false;
  std::vector<Device> devices_;  // Map insertion order
  std::vector<Player> players_;
  std::vector<std::pair<std::string, Track>> tracks_;
  std::map<std::string, std::string> pending_;  // key -> host name
  json::Value iface_;                           // { address, mac, broadcast } or null
};

// Title, artist and more for one rekordbox track from a player's database
// server. Throws std::runtime_error with the JavaScript messages.
json::Value queryTrack(const std::string& host, int dbPort, int ourNumber, int slot, int trackType, double trackId, int timeoutMs = 4000);

// Object.entries(os.networkInterfaces()), IPv4 only:
// [[name, [{ address, netmask, family: "IPv4", internal, mac }]]...] in system order.
json::Value networkInterfaces();

class ProLinkClient {
 public:
  // options as ProLinkState, plus bindAddress ("0.0.0.0") and interfaces (a
  // fixed networkInterfaces() result in its [name, entries] form, for tests).
  ProLinkClient(const json::Value& options, std::function<void(const ProLinkState::Event&)> onEvent);
  ~ProLinkClient();
  ProLinkClient(const ProLinkClient&) = delete;
  ProLinkClient& operator=(const ProLinkClient&) = delete;

  void start();  // throws std::runtime_error when the ports are busy
  void stop();
  bool running() const { return running_; }
  json::Value snapshot() const;

 private:
  void run();
  void deliver(const ProLinkState::Events& events);
  json::Value interfaces() const;
  ProLinkState state_;
  std::function<void(const ProLinkState::Event&)> onEvent_;
  std::string bindAddress_ = "0.0.0.0";
  std::optional<json::Value> fixedInterfaces_;
  mutable std::mutex mutex_;
  std::thread worker_;
  platform::TaskThreads lookups_;
  std::atomic<bool> running_{false};
  std::intptr_t sockets_[3] = {-1, -1, -1};  // announce, beat, status
};

}  // namespace prism::logic
