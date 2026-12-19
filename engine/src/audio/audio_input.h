// Sound from an input device (milestone 1E), only analysed, never played: the
// "External FFT" of Audio Analysis, and the LTC (SMPTE timecode) input. A
// device is opened only when audio.config names one. Windows uses WASAPI in
// shared mode; other platforms report it as unavailable for now.
#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "audio/mixer.h"

namespace prism::audio {

class AudioInput {
 public:
  // Interleaved samples at 48 kHz, on the capture thread.
  using Listener = std::function<void(const float* samples, std::size_t frames, int channels)>;
  ~AudioInput() { stop(); }
  // device: an id from inputDevices(), or "default". False with a reason.
  bool start(const std::string& device, std::string* error);
  void stop();
  bool running() const { return running_; }
  const std::string& device() const { return device_; }
  const std::string& deviceName() const { return name_; }
  void setListener(Listener listener);
  // The last kTapFrames frames mixed to mono, for an Analyser.
  void readTap(std::array<float, kTapFrames>& out) const;
  // What a device would deliver (also how tests put sound in).
  void deliver(const float* samples, std::size_t frames, int channels);

  // (id, name) of every input device. Opens none of them.
  static std::vector<std::pair<std::string, std::string>> devices();

 private:
  void run(std::string device, std::string* error, std::atomic<int>* ready);
  std::thread thread_;
  std::atomic<bool> running_{false}, stop_{false};
  std::string device_, name_;
  mutable std::mutex mutex_;
  Listener listener_;
  std::array<float, kTapFrames> tap_{};
  std::size_t at_ = 0;
};

}  // namespace prism::audio
