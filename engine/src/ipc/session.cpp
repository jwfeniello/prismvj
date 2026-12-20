#include "ipc/session.h"

namespace prism::ipc {

using protocol::Command;
using protocol::Event;
using protocol::Message;

namespace {
Message make(Event type, const json::Value& body) { return {static_cast<std::uint16_t>(type), json::serialize(body)}; }

bool isTestCommand(std::uint16_t type) { return type >= 100 && type < 200; }

bool isKnownCommand(std::uint16_t type) {
  switch (static_cast<Command>(type)) {
    case Command::Hello: case Command::ProjectLoad: case Command::ProjectPatch: case Command::FxDefine: case Command::FxRemove:
    case Command::TransportFrame: return true;
    default: return type <= 25 || isTestCommand(type);  // the rest of the documented range
  }
}
}  // namespace

Message Session::error(const std::string& key, const std::string& message) {
  return make(Event::Error, json::Object{{"key", key}, {"message", message}});
}

Message Session::reply(const json::Value* id, bool ok, json::Value payload) {
  json::Object body{{"id", id ? *id : json::Value()}, {"ok", ok}};
  if (ok) body["result"] = std::move(payload);
  else body["error"] = std::move(payload);
  return make(Event::Reply, body);
}

std::vector<Message> Session::hello(const json::Value& body) {
  const json::Value* protocolField = body.find("protocol");
  if (!protocolField || !protocolField->isNumber() || protocolField->asNumber() != protocol::kProtocolVersion) {
    open_ = false;
    const std::string got = protocolField && protocolField->isNumber() ? std::to_string(static_cast<long long>(protocolField->asNumber())) : "none";
    return {error("protocol", "Protocol mismatch: the engine speaks version " + std::to_string(protocol::kProtocolVersion) + ", the client sent " + got + ".")};
  }
  greeted_ = true;
  json::Object features{{"bc", false}, {"floatTargets", false}, {"spout", false}, {"ndi", json::Object{{"available", false}}}};
  return {make(Event::Hello, json::Object{{"protocol", protocol::kProtocolVersion}, {"engine", info_.version}, {"backend", info_.backend},
                                          {"adapter", info_.adapter}, {"testMode", info_.testMode}, {"features", features}})};
}

std::vector<Message> Session::handle(const Message& message) {
  if (!open_) return {};
  json::Value body;
  try {
    body = json::parse(message.body);
  } catch (const json::ParseError& problem) {
    if (!greeted_) open_ = false;
    return {error("parse", std::string("Malformed message: ") + problem.what())};
  }
  if (!body.isObject()) {
    if (!greeted_) open_ = false;
    return {error("parse", "A message body must be a JSON object.")};
  }
  if (!greeted_) {
    if (message.type == static_cast<std::uint16_t>(Command::Hello)) return hello(body);
    open_ = false;
    return {error("handshake", "The first message must be hello.")};
  }

  const json::Value* id = body.find("id");
  if (message.type == static_cast<std::uint16_t>(Command::Hello)) return {error("handshake", "hello was already received.")};
  if (isTestCommand(message.type) && !info_.testMode) return {reply(id, false, "Test commands need --test-mode.")};
  if (handlers_) {
    if (const auto found = handlers_->find(message.type); found != handlers_->end()) {
      try {
        json::Value result = found->second(body);
        if (id) return {reply(id, true, std::move(result))};
        return {};
      } catch (const CommandError& problem) {
        if (id) return {reply(id, false, problem.what())};
        return {error("command:" + std::to_string(message.type), problem.what())};
      } catch (const std::exception& problem) {
        const std::string text = std::string("Engine failure: ") + problem.what();
        if (id) return {reply(id, false, text)};
        return {error("command:" + std::to_string(message.type), text)};
      }
    }
  }
  if (message.type == static_cast<std::uint16_t>(Command::TestGpuError)) return {reply(id, true, json::Object{{"error", 0}})};

  // A request always gets an answer: the caller waits for one.
  if (!isKnownCommand(message.type) && id) return {reply(id, false, "Unknown message type " + std::to_string(message.type) + ".")};
  if (!isKnownCommand(message.type)) return {error("type:" + std::to_string(message.type), "Unknown message type " + std::to_string(message.type) + ".")};
  // Documented but not built yet. Answer requests; report fire-and-forget
  // messages once per type so a 60 Hz stream does not flood the UI.
  if (id) return {reply(id, false, "Not implemented in this engine build.")};
  const std::string key = "unimplemented:" + std::to_string(message.type);
  if (!reported_.insert(key).second) return {};
  return {error(key, "Message type " + std::to_string(message.type) + " is not implemented in this engine build yet.")};
}

}  // namespace prism::ipc
