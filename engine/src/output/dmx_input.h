// Art-Net / sACN input (DMX Shortcuts, docs/cpp-port-plan.md, milestone 2C):
// a port of DmxReceiver in reference/node/dmx-network.cjs. DmxInput is the packet
// logic (budget, source merging by priority and sequence, sACN termination,
// ArtPoll replies) with the clock passed in; DmxReceiver runs it on a UDP
// socket in a worker thread.
#pragma once

#include <atomic>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "output/dmx_packets.h"
#include "protocol/json.h"

namespace prism::output {

class DmxInput {
 public:
  struct Dmx {
    int universe = 0;
    std::array<std::uint8_t, 512> data{};
    std::size_t length = 0;
    std::string source;
    int sequence = 0, priority = 0;
  };
  struct Result {
    std::optional<Dmx> dmx;
    bool poll = false;                 // an ArtPoll arrived
    std::vector<Bytes> replies;        // ArtPollReply packets for the sender
    std::vector<std::string> errors;   // replies that could not be encoded
  };
  struct Stats { std::uint64_t received = 0, rejected = 0, ignored = 0, emitted = 0; };

  // Options as the JavaScript constructor takes them: protocol, port,
  // bindAddress, universes, reuseAddr, multicast, maxPacketsPerSecond,
  // pollReply. Throws std::out_of_range (RangeError) like it.
  explicit DmxInput(const json::Value& options);

  // One datagram from address:port at `timeMs` (a monotonic clock in ms).
  Result receive(const std::uint8_t* packet, std::size_t length, const std::string& address, int port, double timeMs);
  void reset();  // forget sources (stop)
  const Stats& stats() const { return stats_; }

  const std::string& protocol() const { return protocol_; }
  int port() const { return port_; }
  const std::string& bindAddress() const { return bindAddress_; }
  const std::vector<int>& universes() const { return universes_; }  // empty with no filter
  bool filtered() const { return filtered_; }
  bool reuseAddr() const { return reuseAddr_; }
  bool multicast() const { return multicast_; }
  // The address ArtPollReply advertises when pollReply has no ip.
  std::function<std::string()> localAddress;

 private:
  struct Universe {
    std::array<std::uint8_t, 512> data{};
    long length = -1;
    std::optional<std::string> owner;
    int priority = 0;
    double seen = -1e300;
    std::optional<int> lastSequence;
  };
  void accept(Result& result, int universe, const Bytes& data, int sequence, const std::string& source, int priority, double time, const std::string& key);
  std::vector<Bytes> pollReplies(std::vector<std::string>& errors);

  std::string protocol_, bindAddress_;
  int port_ = 0, maxPacketsPerSecond_ = 20000;
  bool filtered_ = false, reuseAddr_ = false, multicast_ = true;
  std::vector<int> universes_;  // insertion order, no duplicates
  std::optional<json::Value> pollReply_;
  std::map<int, Universe> state_;
  double budgetAt_ = 0;
  int budget_ = 0;
  Stats stats_;
};

// DmxInput on a UDP socket: datagrams are handled on a worker thread and the
// callbacks run there.
class DmxReceiver {
 public:
  struct Events {
    std::function<void(const DmxInput::Dmx&)> dmx;
    std::function<void(const std::string& source, int port)> poll;
    std::function<void(const std::string&)> error;
  };
  DmxReceiver(const json::Value& options, Events events);
  ~DmxReceiver();
  DmxReceiver(const DmxReceiver&) = delete;
  DmxReceiver& operator=(const DmxReceiver&) = delete;

  void start();  // throws std::runtime_error when the socket cannot be bound
  void stop();
  bool active() const { return running_; }
  int boundPort() const;  // the bound port (useful with port 0)
  DmxInput::Stats stats() const;

 private:
  void run();
  DmxInput input_;
  Events events_;
  mutable std::mutex mutex_;
  std::thread worker_;
  std::atomic<bool> running_{false};
  std::intptr_t socket_ = -1;
};

}  // namespace prism::output
