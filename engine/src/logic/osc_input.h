// OSC input (docs/cpp-port-plan.md, milestone 2C): a UDP receiver that decodes
// packets with parseOSC (immediate bundles included) and hands each message
// to a callback on its worker thread. Malformed packets are counted and dropped.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#include "protocol/json.h"

namespace prism::logic {

class OscReceiver {
 public:
  struct Stats { std::uint64_t packets = 0, messages = 0, rejected = 0; };
  // message: { address, args }; source: the sender's IPv4 address.
  using Handler = std::function<void(const json::Value& message, const std::string& source, int port)>;

  // port 0 binds an ephemeral port (tests). Throws std::out_of_range for a bad
  // port or address.
  OscReceiver(int port, std::string bindAddress, Handler handler);
  ~OscReceiver();
  OscReceiver(const OscReceiver&) = delete;
  OscReceiver& operator=(const OscReceiver&) = delete;

  void start();  // throws std::runtime_error when the port is busy
  void stop();
  bool active() const { return running_; }
  int boundPort() const;
  Stats stats() const { return {packets_, messages_, rejected_}; }

 private:
  void run();
  int port_;
  std::string bindAddress_;
  Handler handler_;
  std::thread worker_;
  std::atomic<bool> running_{false};
  std::atomic<std::uint64_t> packets_{0}, messages_{0}, rejected_{0};
  std::intptr_t socket_ = -1;
};

}  // namespace prism::logic
