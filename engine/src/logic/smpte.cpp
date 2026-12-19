#include "logic/smpte.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <regex>

namespace prism::logic {

namespace {
constexpr double kPi = 3.14159265358979323846;
const int kSyncWord[16] = {0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1};  // bits 64..79
const double kRates[5] = {23.976, 24, 25, 29.97, 30};
constexpr std::uint32_t kSyncForward = 0x3ffd, kSyncReverse = 0xbffc;

double finite(double value, double fallback = 0) { return std::isfinite(value) ? value : fallback; }
int clampInt(double value, int lo, int hi) { return static_cast<int>(std::min<double>(hi, std::max<double>(lo, std::trunc(finite(value))))); }
double jsRound(double value) { return std::floor(value + 0.5); }
int nominalRate(double fps) {
  const double n = jsRound(finite(fps, 25));
  return n >= 1 && n <= 120 ? static_cast<int>(n) : 25;
}
// Drop-frame only exists for the NTSC family (29.97, 59.94).
bool dropCapable(double fps) { return nominalRate(fps) % 30 == 0; }
int dropCount(double fps) { return static_cast<int>(jsRound(nominalRate(fps) / 15.0)); }  // 2 at 29.97, 4 at 59.94
// JavaScript % (sign of the dividend) for doubles.
double jsMod(double a, double b) { return std::fmod(a, b); }
std::string pad(int value) { char text[16]; std::snprintf(text, sizeof text, "%02d", value); return text; }
}  // namespace

// Real frames per second: 29.97 -> 30000/1001, 23.976 -> 24000/1001.
double frameRate(double fps, bool dropFrame) {
  const double value = finite(fps, 25);
  const int nominal = nominalRate(value);
  if ((dropFrame && dropCapable(value)) || std::abs(value - nominal * 1000.0 / 1001) < 0.005) return nominal * 1000.0 / 1001;
  return value >= 1 && value <= 120 ? value : nominal;
}

Timecode normalizeTimecode(double hours, double minutes, double seconds, double frames, double fps, bool dropFrame) {
  Timecode tc;
  tc.fps = finite(fps, 25) > 0 ? finite(fps, 25) : 25;
  tc.dropFrame = dropFrame && dropCapable(tc.fps);
  const int nominal = nominalRate(tc.fps);
  tc.hours = clampInt(hours, 0, 23);
  tc.minutes = clampInt(minutes, 0, 59);
  tc.seconds = clampInt(seconds, 0, 59);
  tc.frames = clampInt(frames, 0, nominal - 1);
  return tc;
}

// Frame count since 00:00:00:00 (drop-frame labels skipped).
long long timecodeToFrames(const Timecode& raw) {
  const Timecode tc = normalizeTimecode(raw.hours, raw.minutes, raw.seconds, raw.frames, raw.fps, raw.dropFrame);
  const int nominal = nominalRate(tc.fps), totalMinutes = tc.hours * 60 + tc.minutes;
  long long count = static_cast<long long>(tc.hours * 3600 + tc.minutes * 60 + tc.seconds) * nominal + tc.frames;
  if (tc.dropFrame) count -= static_cast<long long>(dropCount(tc.fps)) * (totalMinutes - totalMinutes / 10);
  return count;
}

Timecode framesToTimecode(double count, double fps, bool dropFrame) {
  const int nominal = nominalRate(fps);
  const bool drop = dropFrame && dropCapable(fps);
  const int d = dropCount(fps);
  const double per10 = nominal * 600.0 - (drop ? 9.0 * d : 0);
  const double perDay = per10 * 6 * 24;
  double n = std::floor(finite(count));
  n = jsMod(jsMod(n, perDay) + perDay, perDay);
  if (drop) {
    const double blocks = std::floor(n / per10), rest = jsMod(n, per10);
    n += 9.0 * d * blocks + (rest > d ? d * std::floor((rest - d) / (nominal * 60.0 - d)) : 0);
  }
  Timecode tc;
  tc.hours = static_cast<int>(jsMod(std::floor(n / (nominal * 3600.0)), 24));
  tc.minutes = static_cast<int>(jsMod(std::floor(n / (nominal * 60.0)), 60));
  tc.seconds = static_cast<int>(jsMod(std::floor(n / nominal), 60));
  tc.frames = static_cast<int>(jsMod(n, nominal));
  tc.fps = finite(fps, 25);
  tc.dropFrame = drop;
  return tc;
}

// Real elapsed seconds at the start of the frame.
double timecodeToSeconds(const Timecode& raw) {
  const Timecode tc = normalizeTimecode(raw.hours, raw.minutes, raw.seconds, raw.frames, raw.fps, raw.dropFrame);
  return static_cast<double>(timecodeToFrames(raw)) / frameRate(tc.fps, tc.dropFrame);
}

Timecode secondsToTimecode(double seconds, double fps, bool dropFrame) {
  return framesToTimecode(std::floor(finite(seconds) * frameRate(fps, dropFrame) + 1e-6), fps, dropFrame);
}

// '01:02:03:04' or '01:02:03;04' (';' = drop-frame); '.' also separates and
// frames may be omitted. Dropped drop-frame labels round up to the first valid frame.
std::optional<Timecode> parseTimecode(const std::string& text, double fps, bool dropFrame) {
  static const std::regex pattern(R"(^\s*(\d{1,2})[:.;](\d{1,2})[:.;](\d{1,2})(?:([:.;])(\d{1,3}))?\s*$)");
  std::smatch match;
  const std::string input = text.substr(0, 32);
  if (!std::regex_match(input, match, pattern)) return std::nullopt;
  double rate = finite(fps, 25) > 0 ? finite(fps, 25) : 25;
  const bool drop = (match[4].str() == ";" || dropFrame) && dropCapable(rate);
  if (drop && std::abs(rate - nominalRate(rate)) < 0.005) rate = jsRound(nominalRate(rate) * 100000.0 / 1001) / 100;
  const int hours = std::stoi(match[1]), minutes = std::stoi(match[2]), seconds = std::stoi(match[3]), frames = match[5].matched ? std::stoi(match[5]) : 0;
  if (hours > 23 || minutes > 59 || seconds > 59 || frames >= nominalRate(rate)) return std::nullopt;
  const bool skipped = drop && seconds == 0 && minutes % 10 != 0 && frames < dropCount(rate);
  Timecode tc{hours, minutes, seconds, skipped ? dropCount(rate) : frames, rate, drop};
  return tc;
}

std::string formatTimecode(const Timecode& tc) {
  return pad(tc.hours) + ":" + pad(tc.minutes) + ":" + pad(tc.seconds) + (tc.dropFrame ? ";" : ":") + pad(tc.frames);
}

// The 80 LTC bits of one frame, in transmission order.
std::array<std::uint8_t, 80> ltcBits(const Timecode& raw, double userBits) {
  const Timecode tc = normalizeTimecode(raw.hours, raw.minutes, raw.seconds, raw.frames, raw.fps, raw.dropFrame);
  std::array<std::uint8_t, 80> bits{};
  auto put = [&](int start, int length, std::uint32_t value) { for (int i = 0; i < length; ++i) bits[static_cast<std::size_t>(start + i)] = static_cast<std::uint8_t>((value >> i) & 1); };
  put(0, 4, static_cast<std::uint32_t>(tc.frames % 10));
  put(8, 2, static_cast<std::uint32_t>(tc.frames / 10));
  bits[10] = tc.dropFrame ? 1 : 0;
  put(16, 4, static_cast<std::uint32_t>(tc.seconds % 10));
  put(24, 3, static_cast<std::uint32_t>(tc.seconds / 10));
  put(32, 4, static_cast<std::uint32_t>(tc.minutes % 10));
  put(40, 3, static_cast<std::uint32_t>(tc.minutes / 10));
  put(48, 4, static_cast<std::uint32_t>(tc.hours % 10));
  put(56, 2, static_cast<std::uint32_t>(tc.hours / 10));
  // finite(userBits) >>> (g * 4): ToUint32 of the number.
  const double ub = finite(userBits);
  const auto u = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::fmod(std::trunc(ub), 4294967296.0)) & 0xffffffff);
  for (int g = 0; g < 8; ++g) put(4 + g * 8, 4, (u >> (g * 4)) & 15);
  for (int i = 0; i < 16; ++i) bits[static_cast<std::size_t>(64 + i)] = static_cast<std::uint8_t>(kSyncWord[i]);
  // Polarity correction bit keeps the number of ones even.
  const int polarity = nominalRate(tc.fps) == 25 ? 59 : 27;
  int sum = 0;
  for (std::uint8_t b : bits) sum += b;
  bits[static_cast<std::size_t>(polarity)] = static_cast<std::uint8_t>(sum & 1);
  return bits;
}

// Continuous biphase-mark LTC audio for `frames` consecutive frames.
std::vector<float> generateLTC(const Timecode& first, double framesValue, double sampleRate, double amplitude, double userBits) {
  const double sr = std::min(768000.0, std::max(8000.0, finite(sampleRate, 48000)));
  const double rate = frameRate(first.fps, first.dropFrame);
  const int count = clampInt(framesValue, 0, 100000);
  std::vector<float> out(static_cast<std::size_t>(jsRound(count * sr / rate)));
  std::array<float, 160> halves{};
  const float amp = static_cast<float>(std::min(1.0, std::abs(finite(amplitude, 0.5))));
  const long long base = timecodeToFrames(first);
  float level = -1;
  long long current = -1;
  for (std::size_t i = 0; i < out.size(); ++i) {
    const long long half = std::min<long long>(static_cast<long long>(count) * 160 - 1, static_cast<long long>(std::floor((i + 0.5) * rate * 160 / sr)));
    const long long frame = half / 160;
    if (frame != current) {
      current = frame;
      const auto bits = ltcBits(framesToTimecode(static_cast<double>(base + frame), first.fps, first.dropFrame), userBits);
      for (int b = 0; b < 80; ++b) {
        level = -level;
        halves[static_cast<std::size_t>(b * 2)] = level;
        if (bits[static_cast<std::size_t>(b)]) level = -level;
        halves[static_cast<std::size_t>(b * 2 + 1)] = level;
      }
    }
    // Float32Array: the product is stored as float.
    out[i] = static_cast<float>(static_cast<double>(halves[static_cast<std::size_t>(half - frame * 160)]) * amp);
  }
  return out;
}

std::optional<double> clipTimeFromTimecode(double time, double clipOffsetSeconds, double duration, double inPoint, double outPoint, const std::string& mode) {
  if (!std::isfinite(time) || !(duration > 0) || !std::isfinite(duration)) return std::nullopt;
  const double lo = std::min(1.0, std::max(0.0, finite(inPoint, 0))), hi = std::min(1.0, std::max(lo, finite(outPoint, 1)));
  const double local = time - finite(clipOffsetSeconds);
  if (local < 0) return std::nullopt;
  const double position = local / duration;
  if (position < lo) return lo;
  if (position < hi) return position;
  if (mode == "loop") return hi > lo ? lo + jsMod(position - lo, hi - lo) : lo;
  if (mode == "stop") return std::nullopt;
  return hi;
}

// ---- PrismLTCDecoder ----

LtcDecoder::LtcDecoder(double sampleRate, double lossSeconds) {
  const double sr = std::isfinite(sampleRate) && sampleRate >= 8000 && sampleRate <= 768000 ? sampleRate : 48000;
  sampleRate_ = sr;
  minBit_ = sr / 9600;
  maxBit_ = sr / 400;
  dcCoef_ = 1 - std::exp(-2 * kPi * 20 / sr);
  attack_ = 1 - std::exp(-1 / (0.0005 * sr));
  release_ = 1 - std::exp(-1 / (0.05 * sr));
  lossSamples_ = std::max(1.0, jsRound(lossSeconds * sr));
  reset();
}

void LtcDecoder::reset() {
  dc_ = env_ = prev_ = 0;
  level_ = 0;
  lastEdge_ = -1;
  period_ = sampleRate_ / 2160;
  half_ = false;
  pos_ = 0;
  reg_ = 0;
  filled_ = 0;
  revSince_ = fwdSince_ = -1;
  lastSync_ = -1;
  framePeriod_ = 0;
  measured_ = maxFrame_ = longRun_ = shortRun_ = 0;
  lastFrameSample_ = -1e300;
  signal_ = false;
  errors_ = 0;
}

namespace {
double crossing(double prev, double y, double thr) {
  const double d = y - prev;
  if (d == 0) return 1;
  const double f = (thr - prev) / d;
  return f < 0 ? 0 : f > 1 ? 1 : f;
}
}  // namespace

void LtcDecoder::process(const float* samples, std::size_t n, double startSample) {
  double dc = dc_, env = env_, prev = prev_;
  int level = level_;
  for (std::size_t i = 0; i < n; ++i) {
    double x = samples[i];
    if (!(x > -16 && x < 16)) x = 0;  // NaN / Infinity / absurd input
    dc += (x - dc) * dcCoef_;
    const double y = x - dc;
    const double a = y < 0 ? -y : y;
    env += (a - env) * (a > env ? attack_ : release_);
    if (env > 0.001) {
      const double thr = env * 0.3;
      if (level <= 0 && y > thr) {
        if (level != 0) edge(startSample + static_cast<double>(i) - 1 + crossing(prev, y, thr));
        level = 1;
      } else if (level >= 0 && y < -thr) {
        if (level != 0) edge(startSample + static_cast<double>(i) - 1 + crossing(prev, y, -thr));
        level = -1;
      }
    }
    prev = y;
  }
  dc_ = dc;
  env_ = env;
  prev_ = prev;
  level_ = level;
  checkLoss(startSample + static_cast<double>(n));
}

void LtcDecoder::checkLoss(double nowSample) {
  if (signal_ && nowSample - lastFrameSample_ > lossSamples_) {
    signal_ = false;
    maxFrame_ = 0;
    if (onLoss) onLoss();
  }
}

void LtcDecoder::edge(double t) {
  if (lastEdge_ < 0) { lastEdge_ = t; return; }
  const double iv = t - lastEdge_;
  lastEdge_ = t;
  const double T = period_;
  if (iv > 2.5 * T) {
    bitError();
    shortRun_ = 0;
    // A run of long intervals that still look like bits means the period is far off: re-seed.
    if (iv <= maxBit_) { if (++longRun_ >= 3) { period_ = iv; longRun_ = 0; } } else longRun_ = 0;
    return;
  }
  if (iv < 0.25 * T) {
    bitError();
    longRun_ = 0;
    if (iv * 2 >= minBit_) { if (++shortRun_ >= 3) { period_ = iv * 2; shortRun_ = 0; } } else shortRun_ = 0;
    return;
  }
  longRun_ = shortRun_ = 0;
  if (iv > 0.75 * T) {
    if (half_) bitError();
    adapt(iv);
    push(0, t);
  } else {
    adapt(iv * 2);
    if (half_) { half_ = false; push(1, t); } else half_ = true;
  }
}

void LtcDecoder::adapt(double bitLength) {
  double p = period_ + (bitLength - period_) * 0.08;
  if (p < minBit_) p = minBit_; else if (p > maxBit_) p = maxBit_;
  period_ = p;
}

void LtcDecoder::bitError() {
  half_ = false;
  filled_ = 0;
  revSince_ = fwdSince_ = -1;
  errors_++;
}

void LtcDecoder::push(int value, double t) {
  bits_[static_cast<std::size_t>(pos_)] = static_cast<std::uint8_t>(value);
  pos_ = pos_ == 79 ? 0 : pos_ + 1;
  reg_ = ((reg_ << 1) | static_cast<std::uint32_t>(value)) & 0xffff;
  if (filled_ < 1000) filled_++;
  if (fwdSince_ >= 0) fwdSince_++;
  if (revSince_ >= 0) revSince_++;
  if (reg_ == kSyncForward && filled_ >= 80) {
    if (decode(false, t)) {
      if (fwdSince_ == 80 && lastSync_ >= 0) measure(t - lastSync_);
      lastSync_ = t;
    }
    fwdSince_ = 0;
  } else if (reg_ == kSyncReverse) {
    // Backwards, a frame's data precedes its own sync: require the previous sync one frame earlier.
    if (revSince_ == 80 && filled_ >= 80 && decode(true, t)) lastSync_ = -1;
    revSince_ = 0;
  }
}

int LtcDecoder::bit(int k, bool reverse) const { return reverse ? bits_[static_cast<std::size_t>((pos_ + 143 - k) % 80)] : bits_[static_cast<std::size_t>((pos_ + k) % 80)]; }

int LtcDecoder::field(int start, int length, bool reverse) const {
  int v = 0;
  for (int i = 0; i < length; ++i) v |= bit(start + i, reverse) << i;
  return v;
}

bool LtcDecoder::decode(bool reverse, double t) {
  const int fu = field(0, 4, reverse), su = field(16, 4, reverse), st = field(24, 3, reverse);
  const int mu = field(32, 4, reverse), mt = field(40, 3, reverse), hu = field(48, 4, reverse);
  const int frames = fu + 10 * field(8, 2, reverse);
  const int hours = hu + 10 * field(56, 2, reverse);
  if (fu > 9 || su > 9 || st > 5 || mu > 9 || mt > 5 || hu > 9 || hours > 23 || frames > 29) return false;
  std::uint32_t userBits = 0;
  for (int g = 0; g < 8; ++g) userBits |= static_cast<std::uint32_t>(field(4 + g * 8, 4, reverse)) << (g * 4);
  const bool dropFrame = bit(10, reverse) == 1;
  if (frames > maxFrame_) maxFrame_ = frames;
  frame_.hours = hours;
  frame_.minutes = mu + 10 * mt;
  frame_.seconds = su + 10 * st;
  frame_.frames = frames;
  frame_.dropFrame = dropFrame;
  frame_.colorFrame = bit(11, reverse) == 1;
  frame_.userBits = userBits;
  frame_.sampleTime = t;
  frame_.reverse = reverse;
  frame_.measuredFps = sampleRate_ / (framePeriod_ ? framePeriod_ : period_ * 80);
  frame_.fps = guessFps(frame_.measuredFps, dropFrame);
  lastFrameSample_ = t;
  signal_ = true;
  if (onFrame) onFrame(frame_);
  return true;
}

void LtcDecoder::measure(double samplesPerFrame) {
  if (!(samplesPerFrame > minBit_ * 80 && samplesPerFrame < maxBit_ * 80)) return;
  framePeriod_ = framePeriod_ ? framePeriod_ + (samplesPerFrame - framePeriod_) * 0.1 : samplesPerFrame;
  if (measured_ < 1000) measured_++;
}

// LTC carries no rate field: infer it from the bit rate, the drop-frame flag
// and the highest frame number seen.
double LtcDecoder::guessFps(double measured, bool dropFrame) const {
  if (dropFrame) return 29.97;
  double best = 30, bestErr = INFINITY;
  for (double c : kRates) {
    const bool fractional = std::fmod(c, 1.0) != 0;
    if (jsRound(c) <= maxFrame_ || (fractional && measured_ < 12)) continue;
    const double err = std::abs(std::log(measured / c));
    if (err < bestErr) { bestErr = err; best = c; }
  }
  return best;
}

// ---- TimecodeInput clock ----

void TimecodeClock::reset() {
  locked_ = false;
  good_ = 0;
  hasPrev_ = false;
  jump_ = false;
  anchorT_ = anchorPos_ = 0;
  rate_ = 1;
  floor_ = -1e300;
  lastFrameT_ = -1e300;
}

TimecodeClock::Snapshot TimecodeClock::snapshot(double now) {
  double raw = held_;
  if (locked_) {
    raw = clock(now);
    if (rate_ >= 0) { raw = std::max(raw, floor_); floor_ = raw; }
    held_ = raw;
  }
  Snapshot s;
  s.locked = locked_;
  s.seconds = raw + finite(settings.delayFrames) / frameRate(lastFps_, lastDrop_) + finite(settings.offset);
  s.timecode = formatTimecode(secondsToTimecode(s.seconds, lastFps_, lastDrop_));
  s.fps = lastFps_;
  s.dropFrame = lastDrop_;
  s.userBits = lastUserBits_;
  s.rate = locked_ ? rate_ : 0;
  return s;
}

void TimecodeClock::lock(double t, double pos, double rate, bool jump, std::vector<Event>& events) {
  anchorT_ = t;
  anchorPos_ = pos;
  rate_ = std::abs(rate - 1) < 0.01 ? 1 : std::max(-4.0, std::min(4.0, rate));
  floor_ = -1e300;
  jump_ = false;
  const bool wasLocked = locked_;
  locked_ = true;
  if (!wasLocked || jump) {
    Event event;
    event.name = "lock";
    event.snapshot = snapshot(t);
    event.jump = jump;
    events.push_back(event);
  }
}

void TimecodeClock::unlock(double now, std::vector<Event>& events) {
  if (locked_) held_ = clock(std::min(now, lastFrameT_ + settings.timeout));
  const bool wasLocked = locked_;
  reset();
  if (wasLocked) {
    Event event;
    event.name = "unlock";
    event.heldSeconds = held_;
    events.push_back(event);
  }
}

std::vector<TimecodeClock::Event> TimecodeClock::message(bool lost, const std::array<double, 5>& f, double frameFps, bool dropFrameFlag, double userBits, bool reverse, double sampleRate, double now) {
  std::vector<Event> events;
  if (lost) { unlock(now, events); return events; }
  for (double value : f) if (!std::isfinite(value)) return events;
  const bool automatic = !(finite(settings.fps) > 0);
  double fps = 25;
  if (automatic) { for (double c : kRates) if (c == frameFps) fps = frameFps; }
  else fps = finite(settings.fps);
  const bool dropFrame = dropFrameFlag && dropCapable(fps);
  if (f[3] >= nominalRate(fps) || f[0] > 23 || f[1] > 59 || f[2] > 59) return events;
  // data.hours | 0 etc.
  auto toInt = [](double v) { return static_cast<int>(static_cast<std::int32_t>(static_cast<std::int64_t>(std::trunc(v)))); };
  Timecode tc{toInt(f[0]), toInt(f[1]), toInt(f[2]), toInt(f[3]), fps, dropFrame};
  const double frameStart = timecodeToSeconds(tc), duration = 1 / frameRate(fps, dropFrame);
  const double t = f[4] / sampleRate;
  const double pos = frameStart + (reverse ? -0.2 * duration : duration);
  lastFps_ = fps;
  lastDrop_ = dropFrame;
  const double ub = finite(userBits);
  lastUserBits_ = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::fmod(std::trunc(ub), 4294967296.0)) & 0xffffffff);
  lastFrameT_ = t;
  Event decoded;
  decoded.name = "timecode";
  decoded.timecode = normalizeTimecode(tc.hours, tc.minutes, tc.seconds, tc.frames, tc.fps, tc.dropFrame);
  decoded.label = formatTimecode(decoded.timecode);
  decoded.frameStart = frameStart;
  decoded.userBits = lastUserBits_;
  decoded.reverse = reverse;
  events.push_back(decoded);

  const bool hadPrev = hasPrev_;
  const double prevT = prevT_, prevPos = prevPos_;
  hasPrev_ = true;
  prevT_ = t;
  prevPos_ = pos;
  double rate = NAN;
  if (hadPrev) {
    const double dt = t - prevT;
    if (dt > 1e-4 && dt < 0.5) rate = (pos - prevPos) / dt;
  }
  const bool consistent = std::abs(rate) >= 0.2 && std::abs(rate) <= 4;
  if (!locked_) {
    good_ = consistent ? good_ + 1 : 0;
    if (good_ + 1 >= settings.lockFrames) lock(t, pos, consistent ? rate : 1, false, events);
    return events;
  }
  const double error = pos - clock(t);
  if (std::abs(error) > settings.jumpThreshold) {
    // A jump must be confirmed by a second frame that agrees with it.
    if (jump_ && consistent) lock(t, pos, rate, true, events);
    else jump_ = true;
    return events;
  }
  jump_ = false;
  if (consistent) rate_ += (rate - rate_) * 0.15;
  anchorPos_ = clock(t) + error * 0.25;
  anchorT_ = t;
  return events;
}

std::vector<TimecodeClock::Event> TimecodeClock::state(double now, Snapshot& out) {
  std::vector<Event> events;
  if (locked_ && !settings.offline && now - lastFrameT_ > settings.timeout + 0.05) unlock(now, events);
  out = snapshot(now);
  return events;
}

std::vector<TimecodeClock::Event> TimecodeClock::stop(double now) {
  std::vector<Event> events;
  unlock(now, events);
  return events;
}

}  // namespace prism::logic
