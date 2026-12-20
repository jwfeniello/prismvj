// The audio device (milestone 1E): a thread pulling the mixer into an
// output, at 48 kHz stereo float. Windows uses WASAPI in shared mode,
// event driven, with the system converting to the device format; other
// platforms report the output as unavailable for now.
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace prism::audio {

class AudioOutput {
 public:
  using Render = std::function<void(float* interleaved, std::size_t frames)>;
  ~AudioOutput() { stop(); }
  // (id, name) of the connected outputs; opens nothing.
  static std::vector<std::pair<std::string, std::string>> devices();
  // Starts an output ("default" or an id); false with a reason when it cannot.
  bool start(const std::string& device, Render render, int bufferFrames, std::string* error);
  void stop();
  bool running() const { return running_; }
  const std::string& deviceName() const { return name_; }
  double latency() const { return latency_; }  // seconds, as the device reports
  std::uint64_t framesWritten() const { return written_; }

 private:
  void run(const std::string& wanted, Render render, int bufferFrames, std::string* error, std::atomic<int>* ready);
  std::thread thread_;
  std::atomic<bool> running_{false}, stop_{false};
  std::atomic<std::uint64_t> written_{0};
  std::string name_;
  double latency_ = 0;
};

}  // namespace prism::audio
