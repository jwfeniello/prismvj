// SMPTE / LTC timecode (docs/cpp-port-plan.md, milestone 2B): a port of
// reference/smpte.js (timecode maths, LTC encoding, the TimecodeInput clock) and of
// the decoder in reference/ltc-worklet.js. tests/smpte.test.mjs runs against it
// through native/spec. Audio plumbing stays with the caller: the decoder takes
// sample blocks, the clock takes decoded frames and the current time.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace prism::logic {

struct Timecode {
  int hours = 0, minutes = 0, seconds = 0, frames = 0;
  double fps = 25;
  bool dropFrame = false;
};

double frameRate(double fps, bool dropFrame);
// The JavaScript functions take loose objects; these take their numeric
// fields after Number() (NaN where absent).
Timecode normalizeTimecode(double hours, double minutes, double seconds, double frames, double fps, bool dropFrame);
long long timecodeToFrames(const Timecode& timecode);
Timecode framesToTimecode(double count, double fps, bool dropFrame);
double timecodeToSeconds(const Timecode& timecode);
Timecode secondsToTimecode(double seconds, double fps, bool dropFrame);
std::optional<Timecode> parseTimecode(const std::string& text, double fps, bool dropFrame);
std::string formatTimecode(const Timecode& timecode);  // of a normalized timecode
std::array<std::uint8_t, 80> ltcBits(const Timecode& timecode, double userBits);
std::vector<float> generateLTC(const Timecode& start, double frames, double sampleRate, double amplitude, double userBits);
// clipTimeFromTimecode(); nothing for null.
std::optional<double> clipTimeFromTimecode(double timecodeSeconds, double clipOffsetSeconds, double clipDuration, double inPoint, double outPoint, const std::string& mode);

// PrismLTCDecoder.
struct LtcFrame {
  int hours = 0, minutes = 0, seconds = 0, frames = 0;
  double fps = 25;
  bool dropFrame = false, colorFrame = false, reverse = false;
  std::uint32_t userBits = 0;
  double sampleTime = 0, measuredFps = 0;
};
class LtcDecoder {
 public:
  explicit LtcDecoder(double sampleRate, double lossSeconds = 0.2);
  void reset();
  // Decoded frames go to onFrame, signal loss to onLoss.
  void process(const float* samples, std::size_t count, double startSample);
  void checkLoss(double nowSample);
  std::function<void(const LtcFrame&)> onFrame;
  std::function<void()> onLoss;
  double sampleRate() const { return sampleRate_; }
  std::uint64_t errors() const { return errors_; }

 private:
  void edge(double t);
  void adapt(double bitLength);
  void bitError();
  void push(int bit, double t);
  int bit(int k, bool reverse) const;
  int field(int start, int length, bool reverse) const;
  bool decode(bool reverse, double t);
  void measure(double samplesPerFrame);
  double guessFps(double measured, bool dropFrame) const;

  double sampleRate_, minBit_, maxBit_, dcCoef_, attack_, release_;
  double lossSamples_;
  std::array<std::uint8_t, 80> bits_{};
  LtcFrame frame_;
  double dc_ = 0, env_ = 0, prev_ = 0;
  int level_ = 0;
  double lastEdge_ = -1, period_ = 0;
  bool half_ = false;
  int pos_ = 0;
  std::uint32_t reg_ = 0;
  int filled_ = 0, revSince_ = -1, fwdSince_ = -1;
  double lastSync_ = -1, framePeriod_ = 0;
  int measured_ = 0, maxFrame_ = 0, longRun_ = 0, shortRun_ = 0;
  double lastFrameSample_ = -1e300;
  bool signal_ = false;
  std::uint64_t errors_ = 0;
};

// TimecodeInput's clock: locking, interpolation, jump confirmation, unlock.
class TimecodeClock {
 public:
  struct Settings {
    double fps = 0;  // 0: auto
    double delayFrames = 0, offset = 0;
    int lockFrames = 2;
    double jumpThreshold = 0.25, timeout = 0.25;
    bool offline = false;
  };
  struct Snapshot {
    bool locked = false;
    double seconds = 0;
    std::string timecode;
    double fps = 25;
    bool dropFrame = false;
    std::uint32_t userBits = 0;
    double rate = 0;
  };
  struct Event {
    std::string name;  // lock, unlock, timecode
    Snapshot snapshot;  // lock
    bool jump = false;
    Timecode timecode;  // timecode
    std::string label;
    double frameStart = 0;
    std::uint32_t userBits = 0;
    bool reverse = false;
    double heldSeconds = 0;  // unlock
  };
  Settings settings;
  // A decoded frame from the worklet (or { signal: false }: lost = true).
  // `fields` are hours, minutes, seconds, frames, sampleTime (NaN when not finite).
  std::vector<Event> message(bool lost, const std::array<double, 5>& fields, double frameFps, bool dropFrame, double userBits, bool reverse, double sampleRate, double now);
  std::vector<Event> state(double now, Snapshot& out);
  std::vector<Event> stop(double now);

 private:
  void reset();
  double clock(double t) const { return anchorPos_ + (t - anchorT_) * rate_; }
  void lock(double t, double pos, double rate, bool jump, std::vector<Event>& events);
  void unlock(double now, std::vector<Event>& events);
  Snapshot snapshot(double now);
  bool locked_ = false, jump_ = false, hasPrev_ = false;
  int good_ = 0;
  double prevT_ = 0, prevPos_ = 0, anchorT_ = 0, anchorPos_ = 0, rate_ = 1, floor_ = -1e300, lastFrameT_ = -1e300, held_ = 0;
  double lastFps_ = 25;
  bool lastDrop_ = false;
  std::uint32_t lastUserBits_ = 0;
};

}  // namespace prism::logic
