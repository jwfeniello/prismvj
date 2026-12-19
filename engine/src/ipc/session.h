// One client connection's protocol state, independent of the transport so it
// can be unit-tested: messages in, messages out (docs/engine-protocol.md).
#pragma once

#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "protocol/frame.h"
#include "protocol/json.h"

namespace prism::ipc {

struct EngineInfo {
  std::string version;
  std::string backend = "none";  // "d3d11" once milestone 1A renders
  std::string adapter;
  bool testMode = false;
};

// Thrown by a handler to send a failed reply with this message.
struct CommandError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Runs one command. The returned value is the reply's result (for requests
// with an id); fire-and-forget commands ignore it.
using Handler = std::function<json::Value(const json::Value& body)>;
using Handlers = std::map<std::uint16_t, Handler>;

class Session {
 public:
  explicit Session(EngineInfo info, const Handlers* handlers = nullptr) : info_(std::move(info)), handlers_(handlers) {}

  // Handles one incoming message and returns the messages to send back.
  std::vector<protocol::Message> handle(const protocol::Message& message);

  // False once the session has decided to close the connection (failed
  // handshake). Send the returned messages first, then disconnect.
  bool open() const { return open_; }
  bool greeted() const { return greeted_; }

 private:
  protocol::Message error(const std::string& key, const std::string& message);
  protocol::Message reply(const json::Value* id, bool ok, json::Value payload);
  std::vector<protocol::Message> hello(const json::Value& body);

  EngineInfo info_;
  const Handlers* handlers_;
  bool open_ = true, greeted_ = false;
  std::set<std::string> reported_;  // error keys already sent, like LiveEngine.onError
};

}  // namespace prism::ipc
