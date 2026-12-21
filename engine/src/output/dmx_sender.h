// Art-Net / sACN sender (docs/cpp-port-plan.md, milestone 1F): a port of
// DmxSender in reference/node/dmx-network.cjs. The latest frame per universe goes
// out at most `rate` times a second, only when it changed; unchanged universes
// are repeated every keep-alive interval; sACN announces stream termination
// three times on stop. A worker thread owns the timing.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "output/dmx_packets.h"

namespace prism::output {

class DmxSender {
 public:
  struct Options {
    std::string protocol = "artnet";
    std::string host;  // "" or "multicast": broadcast (Art-Net) / per-universe multicast (sACN)
    int port = 0;      // 0: the protocol's default
    double rate = 44;
    std::string sourceName = "PrismVJ";
    int priority = 100;
    std::optional<Bytes> cid;  // 16 bytes; random when absent
    int keepAliveMs = 0;       // 0: 800 ms for sACN, 1000 ms for Art-Net
    std::string bindAddress = "0.0.0.0";
    int localPort = 0;
  };
  struct Stats {
    std::uint64_t sent = 0, keepAlive = 0, errors = 0;
  };

  // Validates like the JavaScript constructor: std::out_of_range (RangeError)
  // or std::domain_error (TypeError).
  explicit DmxSender(Options options);
  ~DmxSender();
  DmxSender(const DmxSender&) = delete;
  DmxSender& operator=(const DmxSender&) = delete;

  void start();  // throws std::runtime_error when the socket cannot be bound
  void stop();
  bool active() const;
  // Queues the latest frame for a universe (host "" = the sender's target).
  // Returns true when it differs from what was last sent.
  bool send(int universe, const std::uint8_t* data, std::size_t length, const std::string& host = "");
  Stats stats() const;
  std::string lastError() const;
  const Options& options() const { return options_; }

 private:
  struct Entry {
    int universe = 0;
    std::string host;
    std::array<std::uint8_t, 512> data{}, sent{};
    std::size_t length = 0;
    long sentLength = -1;
    bool dirty = false;
    double lastSent = -1e300;
    int sequence = 0;
  };
  void run();
  void transmit(Entry& entry, int options);
  void sendPacket(const Bytes& packet, const std::string& host);
  Options options_;
  std::string defaultHost_;  // empty for sACN multicast
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::map<std::string, Entry> entries_;  // "<host>|<universe>"
  std::vector<std::string> order_;         // insertion order of entries_
  double lastFlush_ = -1e300;
  bool running_ = false, stopping_ = false;
  std::thread worker_;
  std::intptr_t socket_ = -1;
  bool broadcast_ = false;
  Stats stats_;
  std::string lastError_;
};

}  // namespace prism::output
