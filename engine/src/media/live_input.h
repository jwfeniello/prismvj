// Live pictures without a file (milestone 1G): cameras and capture cards
// through Media Foundation, a display through desktop duplication, Spout
// senders and NDI® sources. Each input runs on its own thread and keeps the
// newest frame.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace prism::media {

struct LiveFrame {
  std::vector<std::uint8_t> pixels;  // RGBA, bottom row first (the compositor's texture order)
  std::uint32_t width = 0, height = 0;
  bool alpha = false;
};

struct LiveRequest {
  std::string kind;    // capture, screen, spout, ndi
  std::string device;  // camera link, display id, sender or source name; "" is the first (not for ndi)
  int width = 1280, height = 720;  // wanted from a camera
  bool mirror = false, cursor = true;
  // One input serves every clip that asks for the same.
  std::string key() const;
};

class LiveInput {
 public:
  // Starts `request`. In test mode the device "test" of any kind gives
  // synthetic frames (tests never open a camera or look at the screen).
  LiveInput(const LiveRequest& request, bool testMode);
  ~LiveInput();
  LiveInput(const LiveInput&) = delete;
  LiveInput& operator=(const LiveInput&) = delete;

  // Takes the newest frame if it is newer than `sequence`, and updates it.
  bool take(std::uint64_t& sequence, LiveFrame& frame);
  // Why there is no picture, or "".
  std::string error() const;

 private:
  void run(LiveRequest request, bool testMode);
  void runTest(const LiveRequest& request);
  void runCamera(const LiveRequest& request);
  void runScreen(const LiveRequest& request);
  void runSpout(const LiveRequest& request);
  void runNdi(const LiveRequest& request);
  void publish(LiveFrame frame);
  void fail(const std::string& message);

  mutable std::mutex mutex_;
  LiveFrame newest_;
  std::uint64_t sequence_ = 0;
  std::string error_;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

// Cameras and capture cards: (link for `device`, name). Opens none of them.
std::vector<std::pair<std::string, std::string>> cameras();
// Spout senders running now.
std::vector<std::string> spoutSenders();

}  // namespace prism::media
