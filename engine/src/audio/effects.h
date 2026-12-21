// The audio effects of clips, layers, groups and the composition (milestone
// 1E), after reference/audio-fx.js: EQ, four filters, delay, ping pong, reverb,
// distortion, bit crusher, compressor, limiter, flanger, chorus, phaser,
// tremolo, auto pan, stereo width and gain. Each runs beside its dry signal:
//   in -> [latency compensation] -> dry (1 - mix) -> out
//   in -> effect                 -> wet (mix)     -> out
// Values glide with a 12 ms time constant (setTargetAtTime), except at
// creation. The signal is interleaved stereo float at kSampleRate.
//
// Filters use the Web Audio biquad formulas. The dynamics follow the
// DynamicsCompressor description in the Web Audio specification (6 ms
// look-ahead, make-up gain) but not Chromium's exact release curve.
#pragma once

#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "audio/audio_track.h"

namespace prism::audio {

// One effect instance as stored in the project, its parameters normalized
// against the catalog (bools 0 or 1, choices their index).
struct EffectUpdate {
  std::string id, type;
  bool enabled = true;
  std::map<std::string, double> params;
};

// A value following its target as setTargetAtTime(target, t, 0.012) does.
class Glide {
 public:
  Glide() = default;
  explicit Glide(double value) : value_(value), target_(value) {}
  void set(double target, bool instant) {
    target_ = target;
    if (instant) value_ = target;
  }
  double next();
  double value() const { return value_; }
  double target() const { return target_; }
  bool settled() const { return value_ == target_; }

 private:
  double value_ = 0, target_ = 0;
};

// A stereo-linked compressor with 6 ms look-ahead; also the master limiter.
class Dynamics {
 public:
  Dynamics();
  void set(double thresholdDb, double kneeDb, double ratio, double attackSeconds, double releaseSeconds, bool instant);
  void process(float& left, float& right);
  static int latency();  // frames

 private:
  double shape(double db) const;
  Glide threshold_, knee_, ratio_;
  double attack_ = 0.003, release_ = 0.25;  // seconds
  double attackStep_ = 0, releaseStep_ = 0;
  double reduction_ = 0;  // dB, 0 or below
  double held_ = 0;       // the deepest reduction wanted in the look-ahead window
  int hold_ = 0;
  double makeup_ = 1;
  std::vector<float> ahead_;
  std::size_t at_ = 0;
};

// The reverb's impulse response: decaying noise, its high end progressively
// damped, after preDelay seconds of silence. Left and right, normalized as a
// ConvolverNode does.
struct Impulse {
  std::vector<float> left, right;
};
Impulse reverbImpulse(double size, double decay, double preDelay, double damping);

class Effect {
 public:
  virtual ~Effect() = default;
  // Null for an unknown type.
  static std::unique_ptr<Effect> create(const std::string& type);
  // Applies parameters (cheap when nothing changed). `wait` blocks for work
  // done on another thread (reverb impulses): offline rendering.
  void update(const std::map<std::string, double>& params, double bpm, bool wait);
  void process(float* stereo, std::size_t frames);
  virtual int latency() const { return 0; }
  // Silent input and nothing left ringing: process() passes silence along.
  bool asleep() const { return quiet_ > hold(); }

 protected:
  double param(const char* key) const;
  bool instant() const { return first_; }
  virtual void apply(double bpm) = 0;
  virtual void poll(bool wait) { (void)wait; }
  virtual void run(float* stereo, std::size_t frames) = 0;  // in place, fully wet
  // How long output can stay silent and still come back (frames).
  virtual std::size_t hold() const { return kSampleRate / 10; }

 private:
  std::map<std::string, double> params_;
  double bpm_ = 0;
  bool first_ = true;
  Glide dry_, wet_;
  std::vector<float> wetBuffer_, dryDelay_;
  std::size_t dryAt_ = 0, quiet_ = 0;
};

// An owner's effects in order (AudioEffectChain): instances keep their state
// while their id and type stay; disabled ones are kept but not heard.
class EffectChain {
 public:
  void sync(const std::vector<EffectUpdate>& effects, double bpm, bool wait);
  void process(float* stereo, std::size_t frames);
  bool empty() const { return order_.empty(); }
  bool asleep() const;
  std::vector<std::string> activeIds() const;
  const Effect* effect(const std::string& id) const;
  int latency() const;

 private:
  struct Entry {
    std::string type;
    std::unique_ptr<Effect> effect;
  };
  std::map<std::string, Entry> entries_;
  std::vector<std::pair<std::string, Effect*>> order_;
};

// StereoPannerNode on a stereo signal (equal power).
void panStereo(float pan, float& left, float& right);

}  // namespace prism::audio
