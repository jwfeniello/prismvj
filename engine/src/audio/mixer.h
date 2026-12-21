// The engine's audio mix (docs/cpp-port-plan.md, milestone 1E), after the
// Web Audio graph of reference/engine.js: each clip voice plays its AudioTrack at
// the transport's time, kept in step by slight resampling (up to 2 %) and
// jumping only when it is far off; its gain glides with a 12 ms time
// constant (setTargetAtTime). The signal path, with audio effects at every
// level:
//   voice  gain -> effects -> pan -> its layer
//   layer          effects -> pan -> its group or the master
//   group  gain -> effects -> pan -> the master
//   master gain -> effects -> pan -> limiter (-1 dB, ratio 20, 3 / 100 ms)
// Voices and buses outlive their input while an effect still rings. Peak and
// RMS meters per layer and for the master. update() comes from the frame
// loop; render() from the audio device thread or an offline render.
#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "audio/audio_track.h"
#include "audio/effects.h"

namespace prism::audio {

// The samples an analyser looks at.
constexpr std::size_t kTapFrames = 2048;

struct VoiceUpdate {
  std::string key;  // the voice's media id
  std::string clipId;
  std::shared_ptr<const AudioTrack> track;
  double time = 0;  // seconds into the track now
  double rate = 1;  // track seconds per second (negative backwards, 0 paused)
  double gain = 0, pan = 0;  // the clip's own pan
  std::string layerId;
  std::vector<EffectUpdate> effects;
};
struct BusUpdate {
  double gain = 1, pan = 0;
  std::string groupId;  // layers only: "" mixes into the master
  std::vector<EffectUpdate> effects;
};
struct MixUpdate {
  std::vector<VoiceUpdate> voices;
  std::map<std::string, BusUpdate> layers, groups;
  BusUpdate master;
  double bpm = 120;
  bool wait = false;  // offline: wait for work effects do on other threads
};
struct Meter {
  float peak[2] = {0, 0}, rms[2] = {0, 0};
};

class Mixer {
 public:
  Mixer();
  void update(const MixUpdate& update);
  // Before rendering starts after a pause (a sound device opens): levels are
  // where they should be now, what has ended is gone, and what plays fades in.
  void settle();
  // Interleaved stereo float frames.
  void render(float* out, std::size_t frames);
  Meter master() const;
  std::map<std::string, Meter> layers() const;
  std::size_t activeVoices() const;
  // Taps for analysis, after the effects and pan of "layer|<id>", "group|<id>"
  // and "clip|<id>", and after the limiter for "composition|". readTap gives
  // the last kTapFrames frames, mixed to mono (silence for an unknown tap).
  void setTaps(const std::vector<std::string>& names);
  void readTap(const std::string& name, std::array<float, kTapFrames>& out) const;
  // Gets every block of the finished mix (on the thread that renders it); null: nobody.
  void setListener(std::function<void(const float* stereo, std::size_t frames)> listener);
  // Samples rendered since the start (the mixer's clock).
  std::uint64_t clock() const;

 private:
  struct Voice {
    std::shared_ptr<const AudioTrack> track;
    double position = 0;           // frames into the track
    double target = 0, rate = 0;   // at targetClock
    std::uint64_t targetClock = 0;
    Glide gain, pan;
    std::string layerId, clipId;
    EffectChain effects;
    bool fresh = true;
  };
  struct Bus {
    Glide gain{1}, pan;
    std::string groupId;
    EffectChain effects;
    std::vector<float> mix;
    bool fed = false, fresh = true;
    Meter meter;
    void set(const BusUpdate& update, double bpm, bool wait);
  };
  static void feed(Bus& bus, std::size_t frames);
  static void finish(Bus& bus, float* out, std::size_t frames);

  struct Tap {
    std::array<float, kTapFrames> samples{};
    std::size_t at = 0;
    bool fed = false;
  };
  void tap(const std::string& name, const float* stereo, std::size_t frames);

  mutable std::mutex mutex_;
  std::map<std::string, Tap> taps_;
  std::map<std::string, Voice> voices_;
  std::map<std::string, Bus> layers_, groups_;
  Bus master_;
  Dynamics limiter_;
  std::vector<float> scratch_;
  std::uint64_t clock_ = 0;
  std::function<void(const float*, std::size_t)> listener_;
};

}  // namespace prism::audio
