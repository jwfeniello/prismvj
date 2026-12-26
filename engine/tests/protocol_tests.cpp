// Unit tests for the protocol framing, the JSON reader/writer and the session
// state machine. Plain asserts for now; doctest arrives with vcpkg.
#include <chrono>
#include <cstdio>
#include <mutex>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>

#include "core/engine.h"
#include "ipc/session.h"
#include "logic/apc_manager.h"
#include "output/dmx_input.h"
#include "logic/playback.h"
#include "output/dmx_sender.h"
#include "output/pace.h"
#include "platform/clock.h"
#include "platform/shared_memory.h"
#include "platform/fair_mutex.h"
#include "platform/task_threads.h"
#include "protocol/frame.h"
#include "protocol/json.h"
#include "status/frame_ring.h"
#include "status/status_block.h"
#include "status/status_layout.h"
#ifdef PRISM_HAS_GPU
#include "output/display_windows.h"
#endif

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

std::string uniqueName(const char* prefix) {
  return std::string(prefix) + "-" + std::to_string(static_cast<long long>(platform::now() * 1e6));
}

TEST(status_block_round_trip_and_layout) {
  const std::string name = uniqueName("prismvj-status-test");
  status::StatusWriter writer(name);
  const auto reader = platform::SharedMemory::open(name, status::kBlockSize);
  std::vector<std::uint8_t> copy(status::kBlockSize);
  CHECK(status::readConsistent(reader.data(), copy.data()));
  CHECK(status::get<std::uint32_t>(copy.data(), status::offset::magic) == status::kMagic);
  CHECK(std::memcmp(copy.data(), "PRSM", 4) == 0);
  CHECK(status::get<std::uint64_t>(copy.data(), status::offset::sequence) == 0);

  status::Frame frame;
  frame.time = 12.5;
  frame.frame = 7;
  frame.fps = 60;
  frame.voices = 3;
  frame.tail = R"({"ok":true})";
  writer.write(frame);
  CHECK(status::readConsistent(reader.data(), copy.data()));
  CHECK(status::get<std::uint64_t>(copy.data(), status::offset::sequence) == 2);
  CHECK(status::get<double>(copy.data(), status::offset::time) == 12.5);
  CHECK(status::get<std::uint64_t>(copy.data(), status::offset::frame) == 7);
  CHECK(status::get<float>(copy.data(), status::offset::fps) == 60.0f);
  CHECK(status::get<std::uint32_t>(copy.data(), status::offset::voices) == 3);
  const auto at = status::get<std::uint32_t>(copy.data(), status::offset::tailOffset);
  const auto length = status::get<std::uint32_t>(copy.data(), status::offset::tailLength);
  CHECK(std::string(reinterpret_cast<const char*>(copy.data() + at), length) == R"({"ok":true})");

  // Meters and spectra sit before the tail, which moves behind them.
  frame.meters = {{0.5f, 0.25f, 0.1f, 0.05f}, {1, 0, 0, 0}};
  frame.spectra.resize(1);
  frame.spectra[0][63] = 0.75f;
  writer.write(frame);
  CHECK(status::readConsistent(reader.data(), copy.data()));
  CHECK(status::get<std::uint32_t>(copy.data(), status::offset::meters) == 2 && status::get<std::uint32_t>(copy.data(), status::offset::spectra) == 1);
  CHECK(status::get<float>(copy.data(), status::meterAt(0) + 4) == 0.25f && status::get<float>(copy.data(), status::meterAt(1)) == 1.0f);
  CHECK(status::get<float>(copy.data(), status::spectrumAt(2, 0) + 63 * 4) == 0.75f);
  const auto behind = status::get<std::uint32_t>(copy.data(), status::offset::tailOffset);
  CHECK(behind == at + 2 * 16 + 256 && std::string(reinterpret_cast<const char*>(copy.data() + behind), length) == R"({"ok":true})");
  frame.meters.clear();
  frame.spectra.clear();

  frame.tail.assign(status::kBlockSize, 'x');
  writer.write(frame);
  CHECK(status::readConsistent(reader.data(), copy.data()));
  const auto overflowLength = status::get<std::uint32_t>(copy.data(), status::offset::tailLength);
  CHECK(std::string(reinterpret_cast<const char*>(copy.data() + at), overflowLength).find("too long") != std::string::npos);
  // The name is taken while the writer lives.
  CHECK(throws([&] { status::StatusWriter again(name); }));
}

TEST(status_reads_are_never_torn) {
  const std::string name = uniqueName("prismvj-status-race");
  status::StatusWriter writer(name);
  const auto reader = platform::SharedMemory::open(name, status::kBlockSize);
  std::atomic<bool> done{false};
  std::thread writing([&] {
    status::Frame frame;
    for (std::uint64_t i = 1; i <= 20000; ++i) {
      frame.frame = i;
      frame.time = static_cast<double>(i);  // readers check time == frame
      frame.tail = "{\"n\":" + std::to_string(i) + "}";
      writer.write(frame);
    }
    done = true;
  });
  std::vector<std::uint8_t> copy(status::kBlockSize);
  int consistent = 0, torn = 0;
  while (!done) {
    if (!status::readConsistent(reader.data(), copy.data())) continue;
    ++consistent;
    const auto frameNumber = status::get<std::uint64_t>(copy.data(), status::offset::frame);
    const auto at = status::get<std::uint32_t>(copy.data(), status::offset::tailOffset);
    const auto length = status::get<std::uint32_t>(copy.data(), status::offset::tailLength);
    const std::string tail(reinterpret_cast<const char*>(copy.data() + at), length);
    if (status::get<double>(copy.data(), status::offset::time) != static_cast<double>(frameNumber)) ++torn;
    else if (frameNumber && tail != "{\"n\":" + std::to_string(frameNumber) + "}") ++torn;
  }
  writing.join();
  CHECK(consistent > 0);
  CHECK(torn == 0);
}

TEST(engine_test_render_advances_frames_and_publishes_status) {
  const std::string name = uniqueName("prismvj-engine-test");
  core::Options options;
  options.testMode = true;
  options.statusName = name;
  core::Engine engine(options);
  ipc::Session session(engine.info(PRISM_ENGINE_VERSION), &engine.handlers());
  session.handle(msg(protocol::Command::Hello, R"({"protocol":0})"));
  const auto first = body(session.handle(msg(protocol::Command::TestRender, R"({"id":1,"now":10})"))[0]);
  CHECK(first.find("ok")->asBool() && first.find("result")->find("frame")->asNumber() == 1);
  const auto second = body(session.handle(msg(protocol::Command::TestRender, R"({"id":2,"now":10.5})"))[0]);
  CHECK(second.find("result")->find("frame")->asNumber() == 2);
  const auto reader = platform::SharedMemory::open(name, status::kBlockSize);
  std::vector<std::uint8_t> copy(status::kBlockSize);
  CHECK(status::readConsistent(reader.data(), copy.data()));
  CHECK(status::get<std::uint64_t>(copy.data(), status::offset::frame) == 2);
  CHECK(status::get<double>(copy.data(), status::offset::time) == 10.5);
  CHECK(status::get<float>(copy.data(), status::offset::fps) == 2.0f);
}

TEST(frame_ring_returns_the_newest_complete_frame) {
  const std::string name = uniqueName("prismvj-ring-test");
  ring::FrameRing writer(name, 16);
  auto reader = platform::SharedMemory::open(name, ring::regionSize(16));
  std::vector<std::uint8_t> out(16 * 4);
  ring::Snapshot snapshot;
  CHECK(!ring::readNewest(reader.data(), out.data(), out.size(), snapshot));  // empty ring
  for (std::uint64_t frame = 1; frame <= 6; ++frame) {  // wraps the four slots
    std::vector<std::uint8_t> pixels(2 * 2 * 4, static_cast<std::uint8_t>(frame));
    CHECK(writer.write(pixels.data(), 2, 2, 0.5 * static_cast<double>(frame), frame) == static_cast<int>((frame - 1) % 4));
  }
  CHECK(ring::readNewest(reader.data(), out.data(), out.size(), snapshot));
  CHECK(snapshot.frame == 6 && snapshot.width == 2 && snapshot.height == 2 && snapshot.stamp == 3.0 && snapshot.slot == 1);
  CHECK(out[0] == 6 && out[15] == 6);
  std::vector<std::uint8_t> tooLarge(5 * 4 * 4);
  CHECK(writer.write(tooLarge.data(), 5, 4, 0, 7) == -1);
  // Rows further apart than they are long (mapped GPU memory) arrive packed.
  std::uint8_t apart[2 * 12] = {}, packed[2 * 2 * 4] = {};
  for (int y = 0; y < 2; ++y) for (int x = 0; x < 8; ++x) apart[y * 12 + x] = static_cast<std::uint8_t>(1 + y * 8 + x);
  CHECK(writer.write(apart, 2, 2, 3.0, 99, 12) >= 0);
  ring::Snapshot pitched;
  CHECK(ring::readNewest(writer.region(), packed, sizeof packed, pitched) && pitched.frame == 99);
  bool inOrder = true;
  for (int i = 0; i < 16; ++i) inOrder = inOrder && packed[i] == i + 1;
  CHECK(inOrder);
}

TEST(frame_ring_reads_are_never_torn) {
  const std::string name = uniqueName("prismvj-ring-race");
  constexpr std::uint32_t W = 64, H = 64;
  ring::FrameRing writer(name, W * H);
  auto reader = platform::SharedMemory::open(name, ring::regionSize(W * H));
  std::atomic<bool> done{false};
  std::thread writing([&] {
    std::vector<std::uint8_t> pixels(W * H * 4);
    for (std::uint64_t frame = 1; frame <= 5000; ++frame) {
      std::fill(pixels.begin(), pixels.end(), static_cast<std::uint8_t>(frame));
      writer.write(pixels.data(), W, H, static_cast<double>(frame), frame);
    }
    done = true;
  });
  std::vector<std::uint8_t> out(W * H * 4);
  int reads = 0, torn = 0;
  std::uint64_t last = 0;
  while (!done) {
    ring::Snapshot snapshot;
    if (!ring::readNewest(reader.data(), out.data(), out.size(), snapshot)) continue;
    ++reads;
    const auto expected = static_cast<std::uint8_t>(snapshot.frame);
    for (const auto byte : out) if (byte != expected) { ++torn; break; }
    if (snapshot.stamp != static_cast<double>(snapshot.frame) || snapshot.frame < last) ++torn;
    last = snapshot.frame;
  }
  writing.join();
  CHECK(reads > 0);
  CHECK(torn == 0);
}

TEST(json_with_path_copies_only_the_path) {
  const json::Value root = json::parse(R"({"layers":[{"id":"l1","opacity":1,"effects":[{"id":"e1","params":{"amount":0.2}}]},{"id":"l2","opacity":1}],"bpm":120})");
  json::Value out;
  CHECK(json::withPath(root, "layers/l1/effects/e1/params/amount", 0.7, out));
  CHECK(out.find("layers")->asArray()[0].find("effects")->asArray()[0].find("params")->find("amount")->asNumber() == 0.7);
  CHECK(root.find("layers")->asArray()[0].find("effects")->asArray()[0].find("params")->find("amount")->asNumber() == 0.2);  // unchanged
  // The untouched layer is shared, not copied.
  CHECK(&out.find("layers")->asArray()[1].asObject() == &root.find("layers")->asArray()[1].asObject());
  CHECK(json::withPath(root, "layers/1/opacity", 0.5, out) && out.find("layers")->asArray()[1].find("opacity")->asNumber() == 0.5);
  CHECK(json::withPath(root, "layers/l2/blend", "add", out) && out.find("layers")->asArray()[1].find("blend")->asString() == "add");
  CHECK(!json::withPath(root, "layers/l9/opacity", 0.5, out));
  CHECK(!json::withPath(root, "missing/x", 1, out));
  CHECK(!json::withPath(root, "bpm/x", 1, out));
  CHECK(!json::withPath(root, "layers//opacity", 1, out));
}

// The APC manager runs without JavaScript: a plain C++ host sees host mode,
// actions and LED updates.
TEST(apc_manager_host_mode_actions_and_leds) {
  struct Host : logic::ApcHost {
    json::Value state = json::parse(R"({"layers":[{"id":"bottom"},{"id":"top"}],"columns":8,"decks":[{"id":"d1"}],"selectedDeckId":"d1"})");
    std::vector<std::pair<int, std::vector<double>>> sent;
    std::vector<std::string> actions;
    bool refuseSysex = false;
    const json::Value& project() override { return state; }
    json::Value clipsOf(const json::Value& layer) override {
      return layer.find("id")->asString() == "top" ? json::parse(R"([{"id":"c1"},null])") : json::parse("[]");
    }
    json::Value layerState(const std::string& id) override { return id == "top" ? json::parse(R"({"clipId":"c1"})") : json::Value(); }
    json::Value selection() override { return json::parse(R"({"layerId":"top","clipId":null})"); }
    json::Value findClip(const json::Value&) override { return json::Value(); }
    bool recording() override { return false; }
    bool isEnabled(const std::string&) override { return true; }
    void action(const std::string& name, json::Array args) override { actions.push_back(name + " " + json::serialize(args)); }
    bool send(int output, const std::vector<double>& message) override {
      if (refuseSysex && message[0] == 0xf0) return false;
      sent.push_back({output, message});
      return true;
    }
    std::string nowText() override { return "1"; }
  } host;
  logic::ApcManager manager(host);
  manager.scan({{1, "Akai APC40", "in", true, true}}, {{2, "Akai APC40", "out", true, true}});
  CHECK(host.sent.size() == 18);  // identity request, introduction, 16 ring styles
  CHECK(host.sent[1].second == (std::vector<double>{0xf0, 0x47, 0x7f, 0x73, 0x60, 0x00, 0x04, 0x41, 0x08, 0x02, 0x01, 0xf7}));
  CHECK(manager.status().asArray()[0].find("hostMode")->asBool());
  // The identity reply carries the device id; the introduction is sent again with it.
  CHECK(manager.handle({0xf0, 0x7e, 0x00, 0x06, 0x02, 0x47, 0x73, 0x00, 0x19, 0x00, 0x01, 0x00, 0x01, 0x05, 0x00, 0xf7}, "Akai APC40"));
  CHECK(host.sent[18].second[2] == 5);
  // Top grid row = top layer; column 1 holds c1, column 2 is empty and clears the layer.
  CHECK(manager.handle({0x90, 0x35, 127}, "Akai APC40"));
  CHECK(manager.handle({0x91, 0x35, 127}, "Akai APC40"));
  CHECK(manager.handle({0x80, 0x35, 0}, "Akai APC40"));
  CHECK(host.actions.size() == 3);
  CHECK(host.actions[0] == R"(clip ["top","c1",true,"apc:Akai APC40:pad:0:0:1"])");
  CHECK(host.actions[1] == R"(clearLayer ["top"])");
  CHECK(host.actions[2] == R"(clip ["top","c1",false,"apc:Akai APC40:pad:0:0:1"])");
  CHECK(!manager.handle({0x90, 0x20, 127}, "Akai APC40"));
  CHECK(!manager.handle({0x90, 0x35, 127}, "Nothing"));
  // The playing clip lights green; a second sync sends nothing new.
  const std::size_t before = host.sent.size();
  manager.sync();
  const auto playing = std::find_if(host.sent.begin() + before, host.sent.end(), [](const auto& s) { return s.second[0] == 0x90 && s.second[1] == 0x35; });
  CHECK(playing != host.sent.end() && playing->second[2] == 1);
  const std::size_t afterFirst = host.sent.size();
  manager.sync();
  CHECK(host.sent.size() == afterFirst);
  // A port that refuses SysEx leaves the controller out of host mode.
  Host blocked;
  blocked.refuseSysex = true;
  logic::ApcManager other(blocked);
  other.scan({{1, "Akai APC20", "in", true, true}}, {{2, "Akai APC20", "out", true, true}});
  CHECK(!other.status().asArray()[0].find("hostMode")->asBool());
}

// DMX input on a real socket: frames from the engine's own sender arrive once
// per change, and stopping clears the merge state.
TEST(dmx_receiver_gets_frames_from_the_sender_over_loopback) {
  std::mutex lock;
  std::vector<output::DmxInput::Dmx> frames;
  output::DmxReceiver receiver(json::parse(R"({"port":0,"bindAddress":"127.0.0.1","universes":[3]})"),
                               {[&](const output::DmxInput::Dmx& dmx) { std::lock_guard<std::mutex> guard(lock); frames.push_back(dmx); }, nullptr, nullptr});
  receiver.start();
  CHECK(receiver.active() && receiver.boundPort() > 0);
  output::DmxSender::Options options;
  options.host = "127.0.0.1";
  options.port = receiver.boundPort();
  options.rate = 200;
  output::DmxSender sender(options);
  sender.start();
  const std::uint8_t first[4] = {1, 2, 3, 4}, second[4] = {9, 8, 7, 6};
  auto waitFor = [&](std::size_t count) {
    for (int i = 0; i < 200; ++i) { { std::lock_guard<std::mutex> guard(lock); if (frames.size() >= count) return true; } std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    return false;
  };
  sender.send(3, first, 4);
  sender.send(5, first, 4);  // filtered out
  CHECK(waitFor(1));
  sender.send(3, second, 4);
  CHECK(waitFor(2));
  sender.stop();
  receiver.stop();
  std::lock_guard<std::mutex> guard(lock);
  CHECK(frames.size() == 2);
  CHECK(frames[0].universe == 3 && frames[0].length == 4 && frames[0].data[0] == 1 && frames[0].data[3] == 4 && frames[0].source == "127.0.0.1");
  CHECK(frames[1].data[0] == 9 && frames[1].data[4] == 0);
  const auto stats = receiver.stats();
  CHECK(stats.emitted == 2 && stats.ignored >= 1 && stats.rejected == 0);
  CHECK(throws([] { output::DmxInput(json::parse(R"({"protocol":"sacn","universes":[0]})")); }));
}

TEST(json_apply_patch_operations) {
  const json::Value root = json::parse(R"({"layers":[{"id":"a","opacity":1},{"id":"b","opacity":1},{"id":"c"}],"bpm":120,"meta":{"x":1}})");
  auto ids = [](const json::Value& v) { std::string out; for (const auto& l : v.find("layers")->asArray()) out += l.find("id")->asString(); return out; };
  json::Value out;
  CHECK(json::applyPatch(root, json::parse(R"({"op":"set","path":"layers/b/opacity","value":0.5})"), out));
  CHECK(out.find("layers")->asArray()[1].find("opacity")->asNumber() == 0.5);
  CHECK(root.find("layers")->asArray()[1].find("opacity")->asNumber() == 1);  // the input is unchanged
  CHECK(json::applyPatch(root, json::parse(R"({"op":"insert","path":"layers","index":1,"value":{"id":"n"}})"), out) && ids(out) == "anbc");
  CHECK(json::applyPatch(root, json::parse(R"({"op":"insert","path":"layers","value":{"id":"n"}})"), out) && ids(out) == "abcn");
  CHECK(json::applyPatch(root, json::parse(R"({"op":"insert","path":"layers","index":99,"value":{"id":"n"}})"), out) && ids(out) == "abcn");
  CHECK(json::applyPatch(root, json::parse(R"({"op":"remove","path":"layers/b"})"), out) && ids(out) == "ac");
  CHECK(json::applyPatch(root, json::parse(R"({"op":"remove","path":"meta/x"})"), out) && out.find("meta")->asObject().empty());
  CHECK(json::applyPatch(root, json::parse(R"({"op":"move","path":"layers/c","index":0})"), out) && ids(out) == "cab");
  CHECK(json::applyPatch(root, json::parse(R"({"op":"move","path":"layers/a","index":2})"), out) && ids(out) == "bca");
  // Nothing at the path, wrong container or malformed operations.
  CHECK(!json::applyPatch(root, json::parse(R"({"op":"remove","path":"layers/zz"})"), out));
  CHECK(!json::applyPatch(root, json::parse(R"({"op":"insert","path":"bpm","value":1})"), out));
  CHECK(!json::applyPatch(root, json::parse(R"({"op":"move","path":"layers/a"})"), out));
  CHECK(!json::applyPatch(root, json::parse(R"({"op":"move","path":"layers/a","index":-1})"), out));
  CHECK(!json::applyPatch(root, json::parse(R"({"op":"insert","path":"layers","index":"x","value":1})"), out));
  CHECK(!json::applyPatch(root, json::parse(R"({"op":"frobnicate","path":"layers"})"), out));
  CHECK(!json::applyPatch(root, json::parse(R"({"op":"set","path":"layers//opacity","value":1})"), out));
  CHECK(!json::applyPatch(root, json::parse(R"({"op":"remove","path":""})"), out));
}

TEST(shared_memory_refuses_unsafe_names) {
  CHECK(throws([] { platform::SharedMemory::create("bad/name", 64); }));
  CHECK(throws([] { platform::SharedMemory::create("", 64); }));
  CHECK(throws([] { platform::SharedMemory::open("prismvj-does-not-exist-anywhere", 64); }));
}

#ifdef PRISM_HAS_GPU
// Where outputs go (OutputWindows and prism:output-window-place).
TEST(output_windows_go_to_their_display) {
  using output::placeWindow;
  output::Display laptop, wall;
  laptop.id = "laptop"; laptop.width = 1920; laptop.height = 1080; laptop.primary = true;
  wall.id = "wall"; wall.x = 1920; wall.y = -100; wall.width = 3840; wall.height = 2160;
  output::WindowRequest request{"s", "Output", "wall", 1920, 1080};
  // Over the chosen display, whatever the screen's size.
  auto place = placeWindow(request, {laptop, wall}, false);
  CHECK(place.fullscreen && !place.hidden && place.x == 1920 && place.y == -100 && place.width == 3840 && place.height == 2160);
  // Never over the only display: a window with the screen's shape, inside it.
  request.displayId = "laptop";
  place = placeWindow(request, {laptop}, true);
  CHECK(!place.fullscreen && !place.hidden && place.width == 1536 && place.height == 864 && place.x == 192 && place.y == 108);
  // A display never seen: a window on the primary one. One that went away: hidden.
  request.displayId = "wall";
  place = placeWindow(request, {laptop}, false);
  CHECK(!place.fullscreen && !place.hidden && place.x >= 0 && place.x + place.width <= 1920);
  CHECK(placeWindow(request, {laptop}, true).hidden);
  // Small screens keep their size; nothing breaks without any display.
  request.width = 400;
  request.height = 200;
  place = placeWindow(request, {}, false);
  CHECK(place.width == 400 && place.height == 200);
}
#endif

// Every frame at the engine's own rate, and even steps at half of it, though
// frames come up to 2 ms early or late.
TEST(monitors_get_evenly_spaced_frames) {
  for (const int step : {1, 2, 4}) {
    output::MonitorPace pace{60.0 / step, -1};
    int last = -1, frames = 0, uneven = 0;
    for (int frame = 0; frame < 1200; ++frame) {
      const double now = 100 + frame / 60.0 + 0.002 * std::sin(frame * 1.7);
      if (!pace.ready(now, 60)) continue;
      pace.sent(now);
      if (last >= 0 && frame - last != step) ++uneven;
      last = frame;
      ++frames;
    }
    CHECK(frames == 1200 / step);
    CHECK(uneven == 0);
  }
  // A stall is not made up for with a burst.
  output::MonitorPace pace{30, -1};
  pace.sent(10);
  pace.sent(12);
  CHECK(!pace.ready(12 + 1 / 60.0, 60) && pace.ready(12 + 2 / 60.0, 60));
}

TEST(frames_keep_to_the_display) {
  // How far after a refresh the frames begin, after `seconds`, and the longest change of a step.
  const auto follow = [](double refreshRate, double seconds, double start) {
    const double period = 1 / refreshRate;
    double next = start, most = 0;
    while (next < seconds) {
      const double change = output::towardsDisplay(next, 1 / 60.0, {std::floor(next / period) * period, period});
      most = std::max(most, std::abs(change));
      next += 1 / 60.0 + change;
    }
    return std::pair(next - std::floor(next / period) * period, most);
  };
  for (const double rate : {59.94, 59.9736, 60.0, 60.02, 119.88, 120.0, 240.0})
    for (const double start : {0.0, 0.004, 0.009, 0.0159}) {
      const auto [after, most] = follow(rate, 20, start);
      CHECK(after > 0.0004 && after < 0.0016);
      CHECK(most <= 0.0003);
    }
  // Rates that are no multiple, and no display.
  for (const double rate : {50.0, 75.0, 100.0, 144.0, 30.0}) CHECK(follow(rate, 1, 0.004).second == 0);
  CHECK(output::towardsDisplay(5, 1 / 60.0, {}) == 0);
}

// Playing clips go on between the interface's messages.
TEST(voices_go_on_by_themselves) {
  const auto at = [](const char* play, double position, double direction, double seconds) {
    const std::string voice = std::string("[{\"clipId\":\"a\",\"time\":") + std::to_string(position * 4) + ",\"position\":" + std::to_string(position) +
                              ",\"rate\":1,\"direction\":" + std::to_string(direction) + ",\"play\":" + play + "}]";
    const json::Value moved = logic::advanceVoices(json::parse(voice), seconds);
    return moved.asArray().front().find("time")->asNumber();
  };
  const char* const loop = R"({"length":4,"from":0,"to":1,"end":"loop","fade":0})";
  const char* const hold = R"({"length":4,"from":0,"to":1,"end":"stop","fade":0})";
  CHECK(std::abs(at(loop, 0.5, 1, 0.01) - 2.01) < 1e-6);
  CHECK(std::abs(at(loop, 0.999, 1, 0.01) - 0.006) < 1e-6);
  CHECK(at(hold, 0.999, 1, 0.01) == 4);
  CHECK(std::abs(at(loop, 0.5, -1, 0.01) - 1.99) < 1e-6);
  CHECK(std::abs(at(loop, 0.5, 1, 0) - 2) < 1e-6);
  // Without "play" a voice stays where it was put.
  CHECK(logic::advanceVoices(json::parse(R"([{"clipId":"a","time":2}])"), 0.01).asArray().front().find("time")->asNumber() == 2);
}

// A loop that takes the lock again at once does not keep others out.
TEST(fair_mutex_serves_waiters_in_order) {
  platform::FairMutex mutex;
  std::atomic<bool> stop{false}, held{false};
  std::thread loop([&] { while (!stop) { std::lock_guard lock(mutex); held = true; std::this_thread::sleep_for(std::chrono::milliseconds(5)); } });
  while (!held) std::this_thread::yield();
  const auto started = std::chrono::steady_clock::now();
  for (int i = 0; i < 10; ++i) std::lock_guard lock(mutex);
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  stop = true;
  loop.join();
  CHECK(seconds < 1);  // one turn of the loop each, 20 ms at the most with a coarse timer
}

// Ended tasks go when the next one starts: each kept a thread handle before,
// one per recording, for as long as the engine ran.
TEST(task_threads_do_not_pile_up) {
  platform::TaskThreads tasks;
  std::atomic<int> ran{0};
  std::atomic<bool> release{false};
  tasks.start([&] { while (!release) std::this_thread::yield(); ++ran; });
  std::size_t most = 0;
  for (int i = 1; i <= 50; ++i) {
    tasks.start([&] { ++ran; });
    most = std::max(most, tasks.size());
    while (ran < i) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  CHECK(most < 20);  // the one still running, and what has just ended
  release = true;
  tasks.join();
  CHECK(ran == 51 && tasks.size() == 0);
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
