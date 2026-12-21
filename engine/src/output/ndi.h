// NDI® (network video, https://ndi.video), after the Electron addon's prism_video.cc.
// Only the MIT-licensed headers vendored in native/video/vendor/ndi are
// needed to build; the runtime is the one the user installed, loaded when
// first used (PRISM_NDI_LIBRARY names a DLL explicitly). NDI® is a registered
// trademark of Vizrt NDI AB.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace prism::output {

// The runtime (a const NDIlib_v6*; its header stays out of this one), or null
// with the reason in `error`.
const void* loadNdi(std::string* error = nullptr);
// The sources on the network now: (name, address). Empty without the runtime;
// the first call starts looking, so ask again a moment later.
std::vector<std::pair<std::string, std::string>> ndiSources();

class NdiSender {
 public:
  // Throws std::runtime_error when there is no runtime or it refuses the name.
  explicit NdiSender(std::string name);
  ~NdiSender();
  NdiSender(const NdiSender&) = delete;
  NdiSender& operator=(const NdiSender&) = delete;
  const std::string& name() const { return name_; }
  // RGBA, opaque, bottom row first (Device::readPixels). The newest frame is
  // sent by a thread of its own; one it had no time for is dropped.
  void send(std::vector<std::uint8_t> pixels, std::uint32_t width, std::uint32_t height, double fps);
  std::uint64_t sent() const { return sent_; }

 private:
  void run();
  std::string name_;
  void* instance_ = nullptr;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<std::uint8_t> pixels_;
  std::uint32_t width_ = 0, height_ = 0;
  double fps_ = 60;
  bool fresh_ = false, stop_ = false;
  std::atomic<std::uint64_t> sent_{0};
  std::thread thread_;
};

}  // namespace prism::output
