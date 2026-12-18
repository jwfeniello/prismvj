// Unit tests for the protocol framing, the JSON reader/writer and the session
// state machine. Plain asserts for now; doctest arrives with vcpkg.
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "ipc/session.h"
#include "protocol/frame.h"
#include "protocol/json.h"

using namespace prism;

namespace {
int failures = 0;
std::vector<std::pair<const char*, std::function<void()>>>& registry() {
  static std::vector<std::pair<const char*, std::function<void()>>> tests;
  return tests;
}
struct Register {
  Register(const char* name, std::function<void()> body) { registry().emplace_back(name, std::move(body)); }
};
#define TEST(name) static void name(); static Register register_##name(#name, name); static void name()
#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #condition); ++failures; } } while (0)
template <typename F> bool throws(F&& f) { try { f(); } catch (const std::exception&) { return true; } return false; }

protocol::Message msg(protocol::Command type, const std::string& body) { return {static_cast<std::uint16_t>(type), body}; }
ipc::EngineInfo info(bool testMode = false) { ipc::EngineInfo value; value.version = PRISM_ENGINE_VERSION; value.testMode = testMode; return value; }
json::Value body(const protocol::Message& message) { return json::parse(message.body); }
}  // namespace

TEST(frame_round_trip_in_pieces) {
  auto bytes = protocol::encode(6, R"({"stamp":1.5})");
  const auto second = protocol::encode(1, "{}");
  bytes.insert(bytes.end(), second.begin(), second.end());
  CHECK(bytes[0] == 13 && bytes[4] == 6 && bytes[6] == 0 && bytes[7] == 0);
  protocol::FrameReader reader;
  std::vector<protocol::Message> got;
  for (const auto byte : bytes) {  // one byte at a time, the worst case for a stream
    reader.feed(&byte, 1);
    while (auto message = reader.next()) got.push_back(*message);
  }
  CHECK(got.size() == 2);
  CHECK(got[0].type == 6 && got[0].body == R"({"stamp":1.5})");
  CHECK(got[1].type == 1 && got[1].body == "{}");
  CHECK(reader.buffered() == 0);
}

TEST(frame_rejects_bad_headers) {
  protocol::FrameReader oversized;
  const std::uint8_t huge[8] = {0xff, 0xff, 0xff, 0x7f, 1, 0, 0, 0};
  oversized.feed(huge, 8);
  CHECK(throws([&] { oversized.next(); }));
  protocol::FrameReader reserved;
  const std::uint8_t flagged[8] = {0, 0, 0, 0, 1, 0, 1, 0};
  reserved.feed(flagged, 8);
  CHECK(throws([&] { reserved.next(); }));
  CHECK(throws([] { protocol::encode(1, std::string(protocol::kMaxBody + 1, 'x')); }));
}

TEST(json_parses_and_serializes) {
  const auto value = json::parse(R"( {"a": [1, -2.5e3, true, false, null], "s": "x\"\\\n\u00e9\ud83d\ude00", "o": {}} )");
  CHECK(value.isObject());
  CHECK(value.find("a")->asArray().size() == 5);
  CHECK(value.find("a")->asArray()[1].asNumber() == -2500);
  CHECK(value.find("s")->asString() == "x\"\\\n\xc3\xa9\xf0\x9f\x98\x80");
  CHECK(json::serialize(value) == "{\"a\":[1,-2500,true,false,null],\"o\":{},\"s\":\"x\\\"\\\\\\n\xc3\xa9\xf0\x9f\x98\x80\"}");
  CHECK(json::serialize(json::parse(json::serialize(value))) == json::serialize(value));
}

TEST(json_rejects_invalid_input) {
  for (const char* text : {"", "{", "[1,]", "{\"a\":1,}", "01", "1.", "-", "\"\\x\"", "\"\x01\"", "\"\\ud800\"", "nul", "{} x", "1e999", "{'a':1}"})
    CHECK(throws([&] { json::parse(text); }));
  std::string deep(json::kMaxDepth + 2, '[');
  deep += std::string(json::kMaxDepth + 2, ']');
  CHECK(throws([&] { json::parse(deep); }));
}

TEST(session_handshake) {
  ipc::Session session(info());
  const auto out = session.handle(msg(protocol::Command::Hello, R"({"protocol":0,"client":"electron-editor","app":"0.2.0"})"));
  CHECK(out.size() == 1 && out[0].type == static_cast<std::uint16_t>(protocol::Event::Hello));
  const auto hello = body(out[0]);
  CHECK(hello.find("protocol")->asNumber() == 0);
  CHECK(hello.find("engine")->asString() == PRISM_ENGINE_VERSION);
  CHECK(hello.find("features")->find("ndi")->find("available")->asBool() == false);
  CHECK(session.greeted() && session.open());
  const auto again = session.handle(msg(protocol::Command::Hello, R"({"protocol":0})"));
  CHECK(again.size() == 1 && body(again[0]).find("key")->asString() == "handshake");
  CHECK(session.open());
}

TEST(session_closes_on_protocol_mismatch_or_missing_hello) {
  ipc::Session mismatch(info());
  const auto out = mismatch.handle(msg(protocol::Command::Hello, R"({"protocol":7})"));
  CHECK(out.size() == 1 && body(out[0]).find("key")->asString() == "protocol");
  CHECK(!mismatch.open());
  CHECK(mismatch.handle(msg(protocol::Command::Hello, R"({"protocol":0})")).empty());

  ipc::Session early(info());
  CHECK(body(early.handle(msg(protocol::Command::TransportFrame, "{}"))[0]).find("key")->asString() == "handshake");
  CHECK(!early.open());

  ipc::Session garbage(info());
  CHECK(body(garbage.handle(msg(protocol::Command::Hello, "not json"))[0]).find("key")->asString() == "parse");
  CHECK(!garbage.open());
}

TEST(session_requests_and_unimplemented_commands) {
  ipc::Session session(info(true));
  session.handle(msg(protocol::Command::Hello, R"({"protocol":0})"));
  const auto gpu = body(session.handle(msg(protocol::Command::TestGpuError, R"({"id":4})"))[0]);
  CHECK(gpu.find("id")->asNumber() == 4 && gpu.find("ok")->asBool() && gpu.find("result")->find("error")->asNumber() == 0);
  // A request for something not built yet gets a failed reply.
  const auto load = body(session.handle(msg(protocol::Command::ProjectLoad, R"({"id":5,"project":{}})"))[0]);
  CHECK(load.find("id")->asNumber() == 5 && !load.find("ok")->asBool());
  // A 60 Hz stream reports itself once, not every frame.
  CHECK(session.handle(msg(protocol::Command::TransportFrame, R"({"stamp":1})")).size() == 1);
  CHECK(session.handle(msg(protocol::Command::TransportFrame, R"({"stamp":2})")).empty());
  CHECK(body(session.handle({999, "{}"})[0]).find("key")->asString() == "type:999");
  CHECK(session.open());

  ipc::Session production(info(false));
  production.handle(msg(protocol::Command::Hello, R"({"protocol":0})"));
  const auto refused = body(production.handle(msg(protocol::Command::TestGpuError, R"({"id":1})"))[0]);
  CHECK(!refused.find("ok")->asBool());
}

int main() {
  for (const auto& [name, test] : registry()) {
    const int before = failures;
    try { test(); } catch (const std::exception& problem) { std::fprintf(stderr, "  threw: %s\n", problem.what()); ++failures; }
    std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
  }
  std::printf("%zu tests, %d failed checks\n", registry().size(), failures);
  return failures ? 1 : 0;
}
