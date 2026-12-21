#include "audio/effects.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <list>
#include <mutex>
#include <set>

#include "audio/fft.h"

namespace prism::audio {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = kSampleRate;
constexpr double kMaxDelay = 4;  // seconds
const double kGlideStep = 1 - std::exp(-1.0 / (0.012 * kRate));
constexpr float kSilence = 1e-6f;

double dbToGain(double db) { return std::pow(10.0, db / 20); }
double clampTo(double value, double min, double max) { return std::min(max, std::max(min, value)); }

// DIVISIONS of reference/audio-fx.js, in quarter-note beats.
constexpr double kDivisions[] = {1.0 / 16, 1.0 / 8, 1.0 / 6, 1.0 / 4, 1.0 / 3, 3.0 / 8, 1.0 / 2, 2.0 / 3, 3.0 / 4, 1, 4.0 / 3, 3.0 / 2, 2, 4, 8, 16, 32};
double syncSeconds(double bpm, double division) {
  const auto index = static_cast<std::size_t>(clampTo(std::round(division), 0, std::size(kDivisions) - 1.0));
  return 60 / bpm * kDivisions[index];
}

// ---------------------------------------------------------------- building blocks

// A biquad per channel, with the coefficients of the Web Audio specification.
struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
  double z1[2] = {0, 0}, z2[2] = {0, 0};

  void set(double nb0, double nb1, double nb2, double na0, double na1, double na2) {
    b0 = nb0 / na0; b1 = nb1 / na0; b2 = nb2 / na0; a1 = na1 / na0; a2 = na2 / na0;
  }
  static double omega(double frequency) { return 2 * kPi * clampTo(frequency, 10, kRate / 2 - 1) / kRate; }
  void lowpass(double frequency, double qDb) {
    const double w = omega(frequency), c = std::cos(w), alpha = std::sin(w) / (2 * dbToGain(qDb));
    set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + alpha, -2 * c, 1 - alpha);
  }
  void highpass(double frequency, double qDb) {
    const double w = omega(frequency), c = std::cos(w), alpha = std::sin(w) / (2 * dbToGain(qDb));
    set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + alpha, -2 * c, 1 - alpha);
  }
  void bandpass(double frequency, double q) {
    const double w = omega(frequency), c = std::cos(w), alpha = std::sin(w) / (2 * q);
    set(alpha, 0, -alpha, 1 + alpha, -2 * c, 1 - alpha);
  }
  void notch(double frequency, double q) {
    const double w = omega(frequency), c = std::cos(w), alpha = std::sin(w) / (2 * q);
    set(1, -2 * c, 1, 1 + alpha, -2 * c, 1 - alpha);
  }
  void allpass(double frequency, double q) {
    const double w = omega(frequency), c = std::cos(w), alpha = std::sin(w) / (2 * q);
    set(1 - alpha, -2 * c, 1 + alpha, 1 + alpha, -2 * c, 1 - alpha);
  }
  void peaking(double frequency, double q, double gainDb) {
    const double w = omega(frequency), c = std::cos(w), alpha = std::sin(w) / (2 * q), a = std::pow(10.0, gainDb / 40);
    set(1 + alpha * a, -2 * c, 1 - alpha * a, 1 + alpha / a, -2 * c, 1 - alpha / a);
  }
  void shelf(bool high, double frequency, double gainDb) {
    const double w = omega(frequency), a = std::pow(10.0, gainDb / 40), root = 2 * std::sqrt(a) * std::sin(w) / 2 * std::sqrt(2.0);
    const double c = high ? -std::cos(w) : std::cos(w), sign = high ? -1 : 1;
    set(a * ((a + 1) - (a - 1) * c + root), sign * 2 * a * ((a - 1) - (a + 1) * c), a * ((a + 1) - (a - 1) * c - root),
        (a + 1) + (a - 1) * c + root, sign * -2 * ((a - 1) + (a + 1) * c), (a + 1) + (a - 1) * c - root);
  }
  double run(double x, int channel) {
    const double y = b0 * x + z1[channel];
    z1[channel] = b1 * x - a1 * y + z2[channel];
    z2[channel] = b2 * x - a2 * y;
    return y;
  }
};

// A delay line read with linear interpolation. read(d) is the value written
// d samples before the one about to be written (d >= 1).
class DelayLine {
 public:
  explicit DelayLine(double seconds) {
    std::size_t size = 16;
    while (size < static_cast<std::size_t>(seconds * kRate) + 4) size *= 2;
    data_.assign(size, 0.0f);
  }
  float read(double delay) const {
    delay = clampTo(delay, 1, static_cast<double>(data_.size() - 2));
    const auto whole = static_cast<std::size_t>(delay);
    const auto t = static_cast<float>(delay - static_cast<double>(whole));
    const std::size_t mask = data_.size() - 1;
    return data_[(at_ - whole) & mask] * (1 - t) + data_[(at_ - whole - 1) & mask] * t;
  }
  void write(double value) {
    data_[at_] = static_cast<float>(value);
    at_ = (at_ + 1) & (data_.size() - 1);
  }

 private:
  std::vector<float> data_;
  std::size_t at_ = 0;
};

// An OscillatorNode started at phase 0.
struct Lfo {
  Glide frequency{1};
  int shape = 0;
  double phase = 0;
  double next() {
    double value = 0;
    switch (shape) {
      case 1: value = phase < 0.25 ? 4 * phase : phase < 0.75 ? 2 - 4 * phase : 4 * phase - 4; break;
      case 2: value = phase < 0.5 ? 1 : -1; break;
      case 3: value = phase < 0.5 ? 2 * phase : 2 * phase - 2; break;
      default: value = std::sin(2 * kPi * phase);
    }
    phase += frequency.next() / kRate;
    phase -= std::floor(phase);
    return value;
  }
};

// ---------------------------------------------------------------- convolution

constexpr std::size_t kBlock = 512, kFft = kBlock * 2, kBins = kBlock + 1;

// Half spectra of two real channels, as separate real and imaginary arrays.
struct Spectrum {
  std::array<float, kBins> re[2], im[2];
};
// The spectra of channels packed as left + i right.
void split(const std::array<std::complex<float>, kFft>& z, Spectrum& out) {
  for (std::size_t k = 0; k < kBins; ++k) {
    const std::complex<float> a = z[k], b = std::conj(z[(kFft - k) % kFft]);
    const std::complex<float> left = (a + b) * 0.5f, right = (a - b) * std::complex<float>(0, -0.5f);
    out.re[0][k] = left.real(); out.im[0][k] = left.imag();
    out.re[1][k] = right.real(); out.im[1][k] = right.imag();
  }
}

// Zero-latency stereo convolution: the first block of the impulse directly,
// the rest in uniform partitions, each ready just as it is needed.
class Convolver {
 public:
  explicit Convolver(Impulse impulse) : length_(impulse.left.size()) {
    const std::vector<float>* channels[2] = {&impulse.left, &impulse.right};
    headFrom_ = kBlock;
    for (int c = 0; c < 2; ++c)
      for (std::size_t i = 0; i < kBlock && i < length_; ++i) {
        head_[c][i] = (*channels[c])[i];
        if (head_[c][i] != 0) headFrom_ = std::min(headFrom_, i);
      }
    const std::size_t count = length_ > kBlock ? (length_ - 1) / kBlock : 0;
    parts_.resize(count);
    for (std::size_t p = 0; p < count; ++p) {
      std::array<std::complex<float>, kFft> z{};
      for (std::size_t i = 0; i < kBlock && (p + 1) * kBlock + i < length_; ++i) z[i] = {impulse.left[(p + 1) * kBlock + i], impulse.right[(p + 1) * kBlock + i]};
      fft(z, false);
      split(z, parts_[p]);
    }
    history_.resize(count);
    for (Spectrum& s : history_) s = {};
  }
  std::size_t length() const { return length_; }

  void process(float left, float right, float& outLeft, float& outRight) {
    input_[0][kBlock + at_] = left;
    input_[1][kBlock + at_] = right;
    float sum[2] = {tail_[0][at_], tail_[1][at_]};
    for (int c = 0; c < 2; ++c) {
      const float* newest = &input_[c][kBlock + at_];
      for (std::size_t i = headFrom_; i < kBlock; ++i) sum[c] += head_[c][i] * *(newest - i);
    }
    outLeft = sum[0];
    outRight = sum[1];
    if (++at_ == kBlock) { block(); at_ = 0; }
  }

 private:
  void block() {
    if (!parts_.empty()) {
      std::array<std::complex<float>, kFft> z;
      for (std::size_t i = 0; i < kFft; ++i) z[i] = {input_[0][i], input_[1][i]};
      fft(z, false);
      newest_ = (newest_ + history_.size() - 1) % history_.size();
      split(z, history_[newest_]);
      Spectrum sum{};
      for (std::size_t p = 0; p < parts_.size(); ++p) {
        const Spectrum& x = history_[(newest_ + p) % history_.size()];
        const Spectrum& h = parts_[p];
        for (int c = 0; c < 2; ++c)
          for (std::size_t k = 0; k < kBins; ++k) {
            sum.re[c][k] += x.re[c][k] * h.re[c][k] - x.im[c][k] * h.im[c][k];
            sum.im[c][k] += x.re[c][k] * h.im[c][k] + x.im[c][k] * h.re[c][k];
          }
      }
      // left + i right again; the other half from the channels' symmetry.
      for (std::size_t k = 0; k < kBins; ++k) {
        const std::complex<float> l(sum.re[0][k], sum.im[0][k]), r(sum.re[1][k], sum.im[1][k]);
        z[k] = l + std::complex<float>(-r.imag(), r.real());
        if (k > 0 && k < kBlock) z[kFft - k] = std::conj(l) + std::complex<float>(r.imag(), r.real());
      }
      fft(z, true);
      for (std::size_t i = 0; i < kBlock; ++i) {
        tail_[0][i] = z[kBlock + i].real() / kFft;
        tail_[1][i] = z[kBlock + i].imag() / kFft;
      }
    }
    for (int c = 0; c < 2; ++c) std::copy(input_[c].begin() + kBlock, input_[c].end(), input_[c].begin());
  }

  std::size_t length_, headFrom_ = 0, at_ = 0, newest_ = 0;
  std::array<std::array<float, kBlock>, 2> head_{}, tail_{};
  std::array<std::array<float, kFft>, 2> input_{};
  std::vector<Spectrum> parts_, history_;
};

// ---------------------------------------------------------------- the effects

enum class FilterKind { LowPass, HighPass, BandPass, Notch };
class Filter : public Effect {
 public:
  explicit Filter(FilterKind kind) : kind_(kind) {}

 protected:
  void apply(double) override {
    const bool resonant = kind_ == FilterKind::LowPass || kind_ == FilterKind::HighPass;
    frequency_.set(clampTo(param("frequency"), 20, 20000), instant());
    // Low and high pass Q is in dB: resonance 0..1 runs from Butterworth to +24 dB.
    q_.set(resonant ? -3 + clampTo(param("resonance"), 0, 1) * 27 : clampTo(param("q"), 0.1, 30), instant());
    stale_ = true;
  }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      if (stale_ || !frequency_.settled() || !q_.settled()) {
        stale_ = false;
        const double f = frequency_.next(), q = q_.next();
        if (kind_ == FilterKind::LowPass) filter_.lowpass(f, q);
        else if (kind_ == FilterKind::HighPass) filter_.highpass(f, q);
        else if (kind_ == FilterKind::BandPass) filter_.bandpass(f, q);
        else filter_.notch(f, q);
      }
      for (int c = 0; c < 2; ++c) io[i * 2 + c] = static_cast<float>(filter_.run(io[i * 2 + c], c));
    }
  }

 private:
  FilterKind kind_;
  Glide frequency_, q_;
  Biquad filter_;
  bool stale_ = true;
};

class Eq : public Effect {
 protected:
  void apply(double) override {
    low_.set(clampTo(param("low"), -24, 12), instant());
    mid_.set(clampTo(param("mid"), -24, 12), instant());
    high_.set(clampTo(param("high"), -24, 12), instant());
    frequency_.set(clampTo(param("midFrequency"), 100, 10000), instant());
    stale_ = true;
  }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      if (stale_ || !low_.settled() || !mid_.settled() || !high_.settled() || !frequency_.settled()) {
        stale_ = false;
        bands_[0].shelf(false, 250, low_.next());
        bands_[1].peaking(frequency_.next(), 0.8, mid_.next());
        bands_[2].shelf(true, 4000, high_.next());
      }
      for (int c = 0; c < 2; ++c) {
        double x = io[i * 2 + c];
        for (Biquad& band : bands_) x = band.run(x, c);
        io[i * 2 + c] = static_cast<float>(x);
      }
    }
  }

 private:
  Glide low_, mid_, high_, frequency_;
  Biquad bands_[3];
  bool stale_ = true;
};

class Delay : public Effect {
 protected:
  double seconds(double bpm) const { return clampTo(param("sync") ? syncSeconds(bpm, param("division")) : param("time") / 1000, 0.001, kMaxDelay - 0.01); }
  void apply(double bpm) override {
    time_.set(seconds(bpm) * kRate, instant());
    feedback_.set(clampTo(param("feedback"), 0, 0.95), instant());
  }
  std::size_t hold() const override { return static_cast<std::size_t>(kMaxDelay * kRate) + kSampleRate / 10; }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      const double time = time_.next(), feedback = feedback_.next();
      for (int c = 0; c < 2; ++c) {
        const float echo = lines_[c].read(time);
        lines_[c].write(io[i * 2 + c] + feedback * echo);
        io[i * 2 + c] = echo;
      }
    }
  }
  Glide time_, feedback_;

 private:
  DelayLine lines_[2] = {DelayLine(kMaxDelay), DelayLine(kMaxDelay)};
};

class PingPong : public Effect {
 protected:
  void apply(double bpm) override {
    time_.set(clampTo(param("sync") ? syncSeconds(bpm, param("division")) : param("time") / 1000, 0.001, kMaxDelay - 0.01) * kRate, instant());
    feedback_.set(clampTo(param("feedback"), 0, 0.95), instant());
  }
  std::size_t hold() const override { return static_cast<std::size_t>(2 * kMaxDelay * kRate) + kSampleRate / 10; }
  // One loop of twice the time: A = in + fb^2 A[-2t], left A[-t], right fb A[-2t].
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      const double time = time_.next(), feedback = feedback_.next();
      const double once = line_.read(time), twice = line_.read(2 * time);
      line_.write((io[i * 2] + io[i * 2 + 1]) * 0.5 + feedback * feedback * twice);
      io[i * 2] = static_cast<float>(once);
      io[i * 2 + 1] = static_cast<float>(feedback * twice);
    }
  }

 private:
  Glide time_, feedback_;
  DelayLine line_{2 * kMaxDelay};
};

class Reverb : public Effect {
 public:
  // A future from std::async waits in its destructor: park unfinished work
  // instead, as effects are removed under the mixer's lock.
  ~Reverb() override {
    static std::mutex mutex;
    static std::list<std::future<std::unique_ptr<Convolver>>> parked;
    std::lock_guard lock(mutex);
    parked.remove_if([](const auto& work) { return work.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
    if (pending_.valid()) parked.push_back(std::move(pending_));
  }

 protected:
  void apply(double) override {
    const auto quantize = [](double value, double step) { return std::round(value / step); };
    const std::array<double, 4> key{quantize(clampTo(param("size"), 0.1, 10), 0.05), quantize(clampTo(param("decay"), 0, 1), 0.01),
                                    quantize(clampTo(param("preDelay") / 1000, 0, 0.5), 0.001), quantize(clampTo(param("damping"), 0, 1), 0.01)};
    if (key != wanted_) { wanted_ = key; changed_ = true; }
  }
  // The impulse and its spectra are built on a worker. A newer request waits
  // for the running one, so dragging a slider never piles up work.
  void poll(bool wait) override {
    do {
      if (pending_.valid()) {
        if (!wait && pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        const int next = active_ < 0 ? 0 : 1 - active_;
        slots_[next].convolver = pending_.get();
        for (int i = 0; i < 2; ++i) slots_[i].gain.set(i == next ? 1 : 0, active_ < 0 && wait);
        active_ = next;
      }
      if (!changed_) return;
      changed_ = false;
      pending_ = std::async(std::launch::async, [key = wanted_] {
        return std::make_unique<Convolver>(reverbImpulse(key[0] * 0.05, key[1] * 0.01, key[2] * 0.001, key[3] * 0.01));
      });
    } while (wait);
  }
  std::size_t hold() const override { return static_cast<std::size_t>(11 * kRate); }
  // Two convolvers crossfade when the impulse changes.
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      double sum[2] = {0, 0};
      for (Slot& slot : slots_) {
        if (!slot.convolver) continue;
        float left = 0, right = 0;
        slot.convolver->process(io[i * 2], io[i * 2 + 1], left, right);
        const double gain = slot.gain.next();
        sum[0] += left * gain;
        sum[1] += right * gain;
      }
      io[i * 2] = static_cast<float>(sum[0]);
      io[i * 2 + 1] = static_cast<float>(sum[1]);
    }
    for (Slot& slot : slots_) if (slot.gain.target() == 0 && slot.gain.value() < 1e-4) slot.convolver.reset();
  }

 private:
  struct Slot {
    std::unique_ptr<Convolver> convolver;
    Glide gain;
  };
  Slot slots_[2];
  int active_ = -1;
  std::array<double, 4> wanted_{-1, -1, -1, -1};
  bool changed_ = false;
  std::future<std::unique_ptr<Convolver>> pending_;
};

// Four times oversampling through one windowed-sinc low pass each way.
class Oversampler {
 public:
  static constexpr int kFactor = 4, kHalf = 32, kTaps = 2 * kHalf + 1;
  static constexpr int kLatency = 2 * kHalf / kFactor;  // both ways, in frames
  template <typename Shape>
  float process(float x, Shape shape) {
    static const auto taps = [] {
      std::array<float, kTaps> t{};
      double sum = 0;
      for (int i = 0; i < kTaps; ++i) {
        const double n = i - kHalf, s = n == 0 ? 1 : std::sin(kPi * n / kFactor) / (kPi * n / kFactor);
        const double w = 0.42 + 0.5 * std::cos(kPi * n / (kHalf + 1)) + 0.08 * std::cos(2 * kPi * n / (kHalf + 1));
        t[static_cast<std::size_t>(i)] = static_cast<float>(s * w);
        sum += s * w;
      }
      for (float& v : t) v = static_cast<float>(v / sum);
      return t;
    }();
    inAt_ = (inAt_ + 1) % kIn;
    in_[static_cast<std::size_t>(inAt_)] = x;
    for (int phase = 0; phase < kFactor; ++phase) {
      float up = 0;
      for (int i = phase, n = 0; i < kTaps; i += kFactor, ++n) up += taps[static_cast<std::size_t>(i)] * in_[static_cast<std::size_t>((inAt_ - n + kIn) % kIn)];
      upAt_ = (upAt_ + 1) % kTaps;
      up_[static_cast<std::size_t>(upAt_)] = shape(up * kFactor);
      if (phase == 0) {
        // The output sample lines up with the first of the four.
        out_ = 0;
        for (int i = 0; i < kTaps; ++i) out_ += taps[static_cast<std::size_t>(i)] * up_[static_cast<std::size_t>((upAt_ - i + kTaps) % kTaps)];
      }
    }
    return out_;
  }

 private:
  static constexpr int kIn = kTaps / kFactor + 1;
  std::array<float, kIn> in_{};
  std::array<float, kTaps> up_{};
  int inAt_ = 0, upAt_ = 0;
  float out_ = 0;
};

class Distortion : public Effect {
 public:
  int latency() const override { return Oversampler::kLatency; }

 protected:
  void apply(double) override {
    const double amount = clampTo(param("drive"), 0, 1);
    drive_.set(dbToGain(amount * 36), instant());
    tone_.set(std::min(800 * std::pow(25.0, clampTo(param("tone"), 0, 1)), kRate / 2 - 1), instant());
    level_.set(dbToGain(clampTo(param("output"), -24, 12) - amount * 12), instant());
    stale_ = true;
  }
  void run(float* io, std::size_t frames) override {
    static const float norm = std::tanh(3.0f);
    const auto clip = [](float x) { return std::tanh(3 * std::clamp(x, -1.0f, 1.0f)) / norm; };
    for (std::size_t i = 0; i < frames; ++i) {
      if (stale_ || !tone_.settled()) { stale_ = false; filter_.lowpass(tone_.next(), 1); }
      const double drive = drive_.next(), level = level_.next();
      for (int c = 0; c < 2; ++c) io[i * 2 + c] = static_cast<float>(filter_.run(shapers_[c].process(static_cast<float>(io[i * 2 + c] * drive), clip), c) * level);
    }
  }

 private:
  Glide drive_, tone_, level_;
  Biquad filter_;
  Oversampler shapers_[2];
  bool stale_ = true;
};

class BitCrusher : public Effect {
 protected:
  void apply(double) override {
    levels_ = std::pow(2.0, clampTo(std::round(param("bits")), 1, 16) - 1);
    factor_ = static_cast<int>(clampTo(std::round(param("downsample")), 1, 64));
  }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      if (count_ <= 0) {
        count_ = factor_;
        for (int c = 0; c < 2; ++c) held_[c] = static_cast<float>(clampTo(std::floor(clampTo(io[i * 2 + c], -1, 1) * levels_ + 0.5) / levels_, -1, 1));
      }
      --count_;
      io[i * 2] = held_[0];
      io[i * 2 + 1] = held_[1];
    }
  }

 private:
  double levels_ = 1;
  int factor_ = 1, count_ = 0;
  float held_[2] = {0, 0};
};

class Compressor : public Effect {
 public:
  explicit Compressor(bool limiter) : limiter_(limiter) {}
  int latency() const override { return Dynamics::latency(); }

 protected:
  void apply(double) override {
    const double release = clampTo(param("release") / 1000, 0.01, 1);
    if (limiter_) {
      before_.set(dbToGain(clampTo(param("gain"), 0, 24)), instant());
      dynamics_.set(clampTo(param("threshold"), -30, 0), 0, 20, 0.001, release, instant());
    } else {
      dynamics_.set(clampTo(param("threshold"), -60, 0), clampTo(param("knee"), 0, 40), clampTo(param("ratio"), 1, 20), clampTo(param("attack") / 1000, 0, 1), release, instant());
      after_.set(dbToGain(clampTo(param("makeup"), 0, 24)), instant());
    }
  }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      const double before = before_.next(), after = after_.next();
      float left = static_cast<float>(io[i * 2] * before), right = static_cast<float>(io[i * 2 + 1] * before);
      dynamics_.process(left, right);
      io[i * 2] = static_cast<float>(left * after);
      io[i * 2 + 1] = static_cast<float>(right * after);
    }
  }

 private:
  bool limiter_;
  Glide before_{1}, after_{1};
  Dynamics dynamics_;
};

class Modulated : public Effect {
 protected:
  void applyRate(double bpm) { lfo_.frequency.set(clampTo(param("sync") ? 1 / syncSeconds(bpm, param("division")) : param("rate"), 0.01, 40), instant()); }
  Lfo lfo_;
};

class Flanger : public Modulated {
 protected:
  void apply(double bpm) override {
    const double center = clampTo(param("delay"), 1, 20) / 1000 * kRate;
    center_.set(center, instant());
    depth_.set(center * clampTo(param("depth"), 0, 0.95), instant());
    feedback_.set(clampTo(param("feedback"), -0.95, 0.95), instant());
    applyRate(bpm);
  }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      const double time = center_.next() + depth_.next() * lfo_.next(), feedback = feedback_.next();
      for (int c = 0; c < 2; ++c) {
        const float echo = lines_[c].read(time);
        lines_[c].write(io[i * 2 + c] + feedback * echo);
        io[i * 2 + c] = echo;
      }
    }
  }

 private:
  Glide center_, depth_, feedback_;
  DelayLine lines_[2] = {DelayLine(0.05), DelayLine(0.05)};
};

class Chorus : public Modulated {
 protected:
  void apply(double bpm) override {
    const double center = clampTo(param("delay"), 5, 40) / 1000 * kRate;
    center_.set(center, instant());
    depth_.set(center * 0.5 * clampTo(param("depth"), 0, 1), instant());
    applyRate(bpm);
  }
  // The right channel moves against the left.
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      const double center = center_.next(), sway = depth_.next() * lfo_.next();
      for (int c = 0; c < 2; ++c) {
        const float echo = lines_[c].read(center + (c ? -sway : sway));
        lines_[c].write(io[i * 2 + c]);
        io[i * 2 + c] = echo;
      }
    }
  }

 private:
  Glide center_, depth_;
  DelayLine lines_[2] = {DelayLine(0.1), DelayLine(0.1)};
};

class Phaser : public Modulated {
 protected:
  void apply(double bpm) override {
    stages_ = static_cast<int>(clampTo(std::round(param("stages")), 4, 8));
    const double center = clampTo(param("frequency"), 100, 8000);
    center_.set(center, instant());
    depth_.set(center * 0.9 * clampTo(param("depth"), 0, 1), instant());
    feedback_.set(clampTo(param("feedback"), 0, 0.9), instant());
    applyRate(bpm);
  }
  // Web Audio's feedback loop is one 128-frame quantum long; part of the sound.
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      Biquad stage;
      stage.allpass(center_.next() + depth_.next() * lfo_.next(), 0.7);
      const double feedback = feedback_.next();
      for (int c = 0; c < 2; ++c) {
        double x = io[i * 2 + c] + feedback * loops_[c].read(128);
        for (int s = 0; s < stages_; ++s) {
          Biquad& filter = filters_[s];
          filter.b0 = stage.b0; filter.b1 = stage.b1; filter.b2 = stage.b2; filter.a1 = stage.a1; filter.a2 = stage.a2;
          x = filter.run(x, c);
        }
        loops_[c].write(x);
        io[i * 2 + c] = static_cast<float>(x);
      }
    }
  }

 private:
  Glide center_, depth_, feedback_;
  int stages_ = 6;
  Biquad filters_[8];
  DelayLine loops_[2] = {DelayLine(0.01), DelayLine(0.01)};
};

class Tremolo : public Modulated {
 protected:
  void apply(double bpm) override {
    lfo_.shape = static_cast<int>(clampTo(std::round(param("shape")), 0, 3));
    depth_.set(clampTo(param("depth"), 0, 1) / 2, instant());
    applyRate(bpm);
  }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      const double depth = depth_.next(), gain = 1 - depth + depth * lfo_.next();
      io[i * 2] = static_cast<float>(io[i * 2] * gain);
      io[i * 2 + 1] = static_cast<float>(io[i * 2 + 1] * gain);
    }
  }

 private:
  Glide depth_;
};

class AutoPan : public Modulated {
 protected:
  void apply(double bpm) override {
    lfo_.shape = static_cast<int>(clampTo(std::round(param("shape")), 0, 3));
    depth_.set(clampTo(param("depth"), 0, 1), instant());
    applyRate(bpm);
  }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) panStereo(static_cast<float>(depth_.next() * lfo_.next()), io[i * 2], io[i * 2 + 1]);
  }

 private:
  Glide depth_;
};

class Width : public Effect {
 protected:
  void apply(double) override { width_.set(clampTo(param("width"), 0, 2), instant()); }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      const double mid = (static_cast<double>(io[i * 2]) + io[i * 2 + 1]) / 2, side = (static_cast<double>(io[i * 2]) - io[i * 2 + 1]) / 2 * width_.next();
      io[i * 2] = static_cast<float>(mid + side);
      io[i * 2 + 1] = static_cast<float>(mid - side);
    }
  }

 private:
  Glide width_;
};

class Gain : public Effect {
 protected:
  void apply(double) override { gain_.set(dbToGain(clampTo(param("gain"), -60, 24)) * (param("invert") ? -1 : 1), instant()); }
  void run(float* io, std::size_t frames) override {
    for (std::size_t i = 0; i < frames; ++i) {
      const double gain = gain_.next();
      io[i * 2] = static_cast<float>(io[i * 2] * gain);
      io[i * 2 + 1] = static_cast<float>(io[i * 2 + 1] * gain);
    }
  }

 private:
  Glide gain_;
};

bool silent(const float* samples, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) if (std::abs(samples[i]) > kSilence) return false;
  return true;
}
}  // namespace

// ---------------------------------------------------------------- shared

double Glide::next() {
  if (value_ == target_) return value_;
  value_ += (target_ - value_) * kGlideStep;
  if (std::abs(target_ - value_) <= 1e-9 * std::max(1.0, std::abs(target_))) value_ = target_;
  return value_;
}

void panStereo(float pan, float& left, float& right) {
  pan = std::clamp(pan, -1.0f, 1.0f);
  if (pan == 0) return;
  const double x = pan <= 0 ? pan + 1 : pan;
  const auto gainL = static_cast<float>(std::cos(x * kPi / 2)), gainR = static_cast<float>(std::sin(x * kPi / 2));
  if (pan <= 0) {
    const float l = left + right * gainL, r = right * gainR;
    left = l;
    right = r;
  } else {
    const float l = left * gainL, r = right + left * gainR;
    left = l;
    right = r;
  }
}

Dynamics::Dynamics() : ahead_(static_cast<std::size_t>(latency()) * 2, 0.0f) { set(-24, 30, 12, 0.003, 0.25, true); }

int Dynamics::latency() { return kSampleRate * 6 / 1000; }

void Dynamics::set(double thresholdDb, double kneeDb, double ratio, double attackSeconds, double releaseSeconds, bool instant) {
  threshold_.set(thresholdDb, instant);
  knee_.set(kneeDb, instant);
  ratio_.set(ratio, instant);
  attack_ = std::max(0.001, attackSeconds);
  release_ = std::max(0.001, releaseSeconds);
  attackStep_ = 1 - std::exp(-1.0 / (attack_ * kRate));
  releaseStep_ = 10 / (release_ * kRate);  // release: the time for 10 dB
  makeup_ = std::pow(dbToGain(-shape(0)), 0.6);
}

// Output level for an input level, in dB: straight up to the threshold, a
// smooth bend over the knee, then 1 / ratio.
double Dynamics::shape(double db) const {
  const double threshold = threshold_.value(), knee = knee_.value(), slope = 1 / std::max(1.0, ratio_.value()) - 1;
  if (db <= threshold) return db;
  const double over = db - threshold;
  if (over < knee) return db + slope * over * over / (2 * knee);
  return db + slope * (over - knee / 2);
}

void Dynamics::process(float& left, float& right) {
  if (!threshold_.settled() || !knee_.settled() || !ratio_.settled()) {
    threshold_.next();
    knee_.next();
    ratio_.next();
    makeup_ = std::pow(dbToGain(-shape(0)), 0.6);
  }
  const double level = std::max(std::abs(left), std::abs(right));
  const double db = level > 1e-4 ? 20 * std::log10(level) : -80;
  const double wanted = shape(db) - db;
  // Held for the look-ahead, so the gain does not release between the crests
  // of a wave and is down by the time the peak comes out of the delay.
  if (wanted <= held_ || --hold_ <= 0) {
    held_ = wanted;
    hold_ = latency();
  }
  if (held_ < reduction_) reduction_ += (held_ - reduction_) * attackStep_;
  else reduction_ = std::min(held_, reduction_ + releaseStep_);
  const double gain = (reduction_ == 0 ? 1 : dbToGain(reduction_)) * makeup_;
  std::swap(left, ahead_[at_]);
  std::swap(right, ahead_[at_ + 1]);
  at_ = (at_ + 2) % ahead_.size();
  left = static_cast<float>(left * gain);
  right = static_cast<float>(right * gain);
}

Impulse reverbImpulse(double size, double decay, double preDelay, double damping) {
  // mulberry32, as the JavaScript engine seeds it: the same noise.
  const auto random = [](std::uint32_t& seed) {
    seed += 0x6d2b79f5u;
    std::uint32_t t = (seed ^ (seed >> 15)) * (1u | seed);
    t = (t + (t ^ (t >> 7)) * (61u | t)) ^ t;
    return static_cast<double>(t ^ (t >> 14)) / 4294967296.0;
  };
  const auto pre = static_cast<std::size_t>(std::round(preDelay * kRate)), length = static_cast<std::size_t>(std::max(1.0, std::round(size * kRate)));
  const double exponent = 0.5 + (1 - decay) * 7.5;
  Impulse impulse;
  double power = 0;
  for (int channel = 0; channel < 2; ++channel) {
    std::vector<float>& data = channel ? impulse.right : impulse.left;
    data.assign(pre + length, 0.0f);
    std::uint32_t seed = channel ? 0x85ebca6bu : 0x9e3779b9u;
    double smooth = 0;
    for (std::size_t i = 0; i < length; ++i) {
      const double t = static_cast<double>(i) / static_cast<double>(length), a = damping * 0.97 * std::sqrt(t);
      smooth += (1 - a) * (random(seed) * 2 - 1 - smooth);
      data[pre + i] = static_cast<float>(smooth * std::pow(1 - t, exponent));
      power += static_cast<double>(data[pre + i]) * data[pre + i];
    }
  }
  // ConvolverNode.normalize (the specification's calculateNormalizationScale).
  power = std::max(0.000125, std::sqrt(power / (2.0 * static_cast<double>(pre + length))));
  const auto scale = static_cast<float>(0.00125 / power * (44100 / kRate));
  for (std::vector<float>* data : {&impulse.left, &impulse.right}) for (float& v : *data) v *= scale;
  return impulse;
}

// ---------------------------------------------------------------- Effect

std::unique_ptr<Effect> Effect::create(const std::string& type) {
  if (type == "eq") return std::make_unique<Eq>();
  if (type == "lowpass") return std::make_unique<Filter>(FilterKind::LowPass);
  if (type == "highpass") return std::make_unique<Filter>(FilterKind::HighPass);
  if (type == "bandpass") return std::make_unique<Filter>(FilterKind::BandPass);
  if (type == "notch") return std::make_unique<Filter>(FilterKind::Notch);
  if (type == "delay") return std::make_unique<Delay>();
  if (type == "pingpong") return std::make_unique<PingPong>();
  if (type == "reverb") return std::make_unique<Reverb>();
  if (type == "distortion") return std::make_unique<Distortion>();
  if (type == "bitcrusher") return std::make_unique<BitCrusher>();
  if (type == "compressor") return std::make_unique<Compressor>(false);
  if (type == "limiter") return std::make_unique<Compressor>(true);
  if (type == "flanger") return std::make_unique<Flanger>();
  if (type == "chorus") return std::make_unique<Chorus>();
  if (type == "phaser") return std::make_unique<Phaser>();
  if (type == "tremolo") return std::make_unique<Tremolo>();
  if (type == "autopan") return std::make_unique<AutoPan>();
  if (type == "width") return std::make_unique<Width>();
  if (type == "gain") return std::make_unique<Gain>();
  return nullptr;
}

double Effect::param(const char* key) const {
  const auto found = params_.find(key);
  return found != params_.end() ? found->second : 0;
}

void Effect::update(const std::map<std::string, double>& params, double bpm, bool wait) {
  bpm = clampTo(std::isfinite(bpm) && bpm != 0 ? bpm : 120, 20, 999);
  if (first_ || params != params_ || bpm != bpm_) {
    params_ = params;
    bpm_ = bpm;
    const double mix = clampTo(param("dryWet"), 0, 1);
    dry_.set(1 - mix, first_);
    wet_.set(mix, first_);
    apply(bpm);
    first_ = false;
  }
  poll(wait);
}

void Effect::process(float* stereo, std::size_t frames) {
  const bool quietIn = silent(stereo, frames * 2);
  if (quietIn && asleep()) return;
  wetBuffer_.assign(stereo, stereo + frames * 2);
  run(wetBuffer_.data(), frames);
  const std::size_t delay = static_cast<std::size_t>(latency()) * 2;
  if (dryDelay_.size() != delay) { dryDelay_.assign(delay, 0.0f); dryAt_ = 0; }
  for (std::size_t i = 0; i < frames; ++i) {
    const double dry = dry_.next(), wet = wet_.next();
    for (int c = 0; c < 2; ++c) {
      float x = stereo[i * 2 + c];
      if (delay) {
        std::swap(x, dryDelay_[dryAt_]);
        dryAt_ = (dryAt_ + 1) % delay;
      }
      stereo[i * 2 + c] = static_cast<float>(x * dry + wetBuffer_[i * 2 + c] * wet);
    }
  }
  // Judged on the wet signal: what rings must not be cut while it is mixed out.
  quiet_ = quietIn && silent(wetBuffer_.data(), frames * 2) ? quiet_ + frames : 0;
}

// ---------------------------------------------------------------- EffectChain

void EffectChain::sync(const std::vector<EffectUpdate>& effects, double bpm, bool wait) {
  std::set<std::string> seen;
  order_.clear();
  for (const EffectUpdate& item : effects) {
    if (item.id.empty() || seen.count(item.id)) continue;
    auto found = entries_.find(item.id);
    if (found != entries_.end() && found->second.type != item.type) { entries_.erase(found); found = entries_.end(); }
    if (!item.enabled) { seen.insert(item.id); continue; }
    if (found == entries_.end()) {
      auto effect = Effect::create(item.type);
      if (!effect) continue;
      found = entries_.emplace(item.id, Entry{item.type, std::move(effect)}).first;
    }
    seen.insert(item.id);
    found->second.effect->update(item.params, bpm, wait);
    order_.emplace_back(item.id, found->second.effect.get());
  }
  for (auto it = entries_.begin(); it != entries_.end();) it = seen.count(it->first) ? std::next(it) : entries_.erase(it);
}

void EffectChain::process(float* stereo, std::size_t frames) {
  for (auto& [id, effect] : order_) effect->process(stereo, frames);
}

bool EffectChain::asleep() const {
  return std::all_of(order_.begin(), order_.end(), [](const auto& item) { return item.second->asleep(); });
}

std::vector<std::string> EffectChain::activeIds() const {
  std::vector<std::string> ids;
  for (const auto& [id, effect] : order_) ids.push_back(id);
  return ids;
}

const Effect* EffectChain::effect(const std::string& id) const {
  const auto found = entries_.find(id);
  return found != entries_.end() ? found->second.effect.get() : nullptr;
}

int EffectChain::latency() const {
  int frames = 0;
  for (const auto& [id, effect] : order_) frames += effect->latency();
  return frames;
}

}  // namespace prism::audio
