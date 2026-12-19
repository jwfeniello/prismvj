// The audio device (milestone 1E): a thread pulling the mixer into the
// default output, at 48 kHz stereo float. Windows uses WASAPI in shared mode,
// event driven, with the system converting to the device format; other
// platforms report the output as unavailable for now.
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace prism::audio {

class AudioOutput {
 public:
  using Render = std::function<void(float* interleaved, std::size_t frames)>;
  ~AudioOutput() { stop(); }
  // Starts the default output device; false with a reason when it cannot.
  bool start(Render render, int bufferFrames, std::string* error);
  void stop();
  bool running() const { return running_; }
  const std::string& deviceName() const { return name_; }
  double latency() const { return latency_; }  // seconds, as the device reports
  std::uint64_t framesWritten() const { return written_; }

 private:
  void run(Render render, int bufferFrames, std::string* error, std::atomic<int>* ready);
  std::thread thread_;
  std::atomic<bool> running_{false}, stop_{false};
  std::atomic<std::uint64_t> written_{0};
  std::string name_;
  double latency_ = 0;
};

}  // namespace prism::audio
