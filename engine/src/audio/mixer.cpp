#include "audio/mixer.h"

#include <algorithm>
#include <cmath>

namespace prism::audio {

namespace {
constexpr double kJump = 0.15;       // seconds off before a voice jumps instead of resampling
constexpr double kCorrection = 0.02; // the most a voice speeds up or slows down to catch up

Meter measure(const float* samples, std::size_t frames) {
  Meter meter;
  for (int c = 0; c < 2; ++c) {
    double energy = 0;
    for (std::size_t i = 0; i < frames; ++i) {
      const float v = samples[i * 2 + static_cast<std::size_t>(c)];
      meter.peak[c] = std::max(meter.peak[c], std::abs(v));
      energy += static_cast<double>(v) * v;
    }
    meter.rms[c] = frames ? static_cast<float>(std::sqrt(energy / static_cast<double>(frames))) : 0;
  }
  return meter;
}
}  // namespace

// The master limiter of LiveEngine._ensureAudio().
Mixer::Mixer() { limiter_.set(-1, 0, 20, 0.003, 0.1, true); }

void Mixer::Bus::set(const BusUpdate& update, double bpm, bool wait) {
  gain.set(std::max(0.0, update.gain), fresh);
  pan.set(std::clamp(update.pan, -1.0, 1.0), fresh);
  groupId = update.groupId;
  effects.sync(update.effects, bpm, wait);
  fresh = false;
}

void Mixer::update(const MixUpdate& update) {
  std::lock_guard lock(mutex_);
  for (auto& [key, voice] : voices_) voice.gain.set(0, false);  // voices not in this frame fade out
  for (const VoiceUpdate& next : update.voices) {
    if (!next.track) continue;
    Voice& voice = voices_[next.key];
    if (voice.track != next.track) { voice = Voice{}; voice.track = next.track; }
    voice.target = next.time * kSampleRate;
    voice.rate = next.rate;
    voice.targetClock = clock_;
    voice.gain.set(std::max(0.0, next.gain), false);
    voice.pan.set(std::clamp(next.pan, -1.0, 1.0), voice.fresh);
    voice.layerId = next.layerId;
    voice.clipId = next.clipId;
    voice.effects.sync(next.effects, update.bpm, update.wait);
  }
  const auto sync = [&](std::map<std::string, Bus>& buses, const std::map<std::string, BusUpdate>& wanted) {
    for (auto it = buses.begin(); it != buses.end();) it = wanted.count(it->first) ? std::next(it) : buses.erase(it);
    for (const auto& [id, bus] : wanted) buses[id].set(bus, update.bpm, update.wait);
  };
  sync(layers_, update.layers);
  sync(groups_, update.groups);
  master_.set(update.master, update.bpm, update.wait);
}

void Mixer::setTaps(const std::vector<std::string>& names) {
  std::lock_guard lock(mutex_);
  for (auto it = taps_.begin(); it != taps_.end();) it = std::find(names.begin(), names.end(), it->first) != names.end() ? std::next(it) : taps_.erase(it);
  for (const std::string& name : names) taps_.try_emplace(name);
}

void Mixer::readTap(const std::string& name, std::array<float, kTapFrames>& out) const {
  std::lock_guard lock(mutex_);
  const auto found = taps_.find(name);
  if (found == taps_.end()) { out.fill(0); return; }
  const Tap& tap = found->second;
  std::rotate_copy(tap.samples.begin(), tap.samples.begin() + static_cast<std::ptrdiff_t>(tap.at), tap.samples.end(), out.begin());
}

// Null samples are silence. A tap takes one signal per block.
void Mixer::tap(const std::string& name, const float* stereo, std::size_t frames) {
  if (taps_.empty()) return;
  const auto found = taps_.find(name);
  if (found == taps_.end() || found->second.fed) return;
  Tap& tap = found->second;
  tap.fed = true;
  for (std::size_t i = 0; i < frames; ++i) {
    tap.samples[tap.at] = stereo ? (stereo[i * 2] + stereo[i * 2 + 1]) / 2 : 0;
    tap.at = (tap.at + 1) % kTapFrames;
  }
}

// Clears a bus for the first signal of a block.
void Mixer::feed(Bus& bus, std::size_t frames) {
  if (bus.fed) return;
  bus.fed = true;
  bus.mix.assign(frames * 2, 0.0f);
}

// Gain, effects and pan, then into `out`.
void Mixer::finish(Bus& bus, float* out, std::size_t frames) {
  float* mix = bus.mix.data();
  if (!bus.gain.settled() || bus.gain.value() != 1)
    for (std::size_t i = 0; i < frames; ++i) {
      const auto gain = static_cast<float>(bus.gain.next());
      mix[i * 2] *= gain;
      mix[i * 2 + 1] *= gain;
    }
  bus.effects.process(mix, frames);
  for (std::size_t i = 0; i < frames; ++i) panStereo(static_cast<float>(bus.pan.next()), mix[i * 2], mix[i * 2 + 1]);
  bus.meter = measure(mix, frames);
  for (std::size_t i = 0; i < frames * 2; ++i) out[i] += mix[i];
}

void Mixer::settle() {
  std::lock_guard lock(mutex_);
  for (auto it = voices_.begin(); it != voices_.end();) {
    Glide& gain = it->second.gain;
    const double wanted = gain.target();
    if (wanted == 0) { it = voices_.erase(it); continue; }
    gain.set(0, true);
    gain.set(wanted, false);
    it->second.fresh = true;
    ++it;
  }
  const auto now = [](Bus& bus) { bus.gain.set(bus.gain.target(), true); bus.pan.set(bus.pan.target(), true); };
  for (auto* buses : {&layers_, &groups_}) for (auto& [id, bus] : *buses) now(bus);
  now(master_);
}

void Mixer::render(float* out, std::size_t frames) {
  std::lock_guard lock(mutex_);
  for (auto* buses : {&layers_, &groups_})
    for (auto& [id, bus] : *buses) { bus.fed = false; bus.meter = {}; }
  master_.fed = false;
  for (auto& [name, tap] : taps_) tap.fed = false;
  feed(master_, frames);
  for (auto it = voices_.begin(); it != voices_.end();) {
    Voice& voice = it->second;
    const bool gone = voice.gain.target() == 0 && voice.gain.value() < 1e-4 && !voice.fresh;
    if (gone && voice.effects.asleep()) { it = voices_.erase(it); continue; }
    scratch_.resize(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
      const double expected = voice.target + static_cast<double>(clock_ + i - voice.targetClock) * voice.rate;
      const double error = expected - voice.position;
      if (voice.fresh || std::abs(error) > kJump * kSampleRate) {
        voice.position = expected;
        voice.fresh = false;
      }
      const double gain = voice.gain.next();
      float left = 0, right = 0;
      // A paused voice is silent (the element pauses), not a held sample.
      if (voice.rate != 0) voice.track->read(voice.position, left, right);
      scratch_[i * 2] = static_cast<float>(left * gain);
      scratch_[i * 2 + 1] = static_cast<float>(right * gain);
      // Catch up (or fall back) by slight resampling, never more than 2 %.
      const double correction = voice.rate == 0 ? 0 : std::clamp(error / (0.5 * kSampleRate), -kCorrection, kCorrection) * std::abs(voice.rate);
      voice.position += voice.rate + correction;
    }
    voice.effects.process(scratch_.data(), frames);
    const auto layer = layers_.find(voice.layerId);
    Bus& bus = layer != layers_.end() ? layer->second : master_;
    feed(bus, frames);
    for (std::size_t i = 0; i < frames; ++i) {
      panStereo(static_cast<float>(voice.pan.next()), scratch_[i * 2], scratch_[i * 2 + 1]);
      bus.mix[i * 2] += scratch_[i * 2];
      bus.mix[i * 2 + 1] += scratch_[i * 2 + 1];
    }
    if (!gone) tap("clip|" + voice.clipId, scratch_.data(), frames);
    ++it;
  }
  // A bus without input still runs while its effects ring.
  for (auto& [id, bus] : layers_) {
    if (!bus.fed && bus.effects.asleep()) continue;
    feed(bus, frames);
    const auto group = groups_.find(bus.groupId);
    Bus& next = group != groups_.end() ? group->second : master_;
    feed(next, frames);
    finish(bus, next.mix.data(), frames);
    tap("layer|" + id, bus.mix.data(), frames);
  }
  for (auto& [id, bus] : groups_) {
    if (!bus.fed && bus.effects.asleep()) continue;
    feed(bus, frames);
    finish(bus, master_.mix.data(), frames);
    tap("group|" + id, bus.mix.data(), frames);
  }
  std::fill(out, out + frames * 2, 0.0f);
  finish(master_, out, frames);
  for (std::size_t i = 0; i < frames; ++i) limiter_.process(out[i * 2], out[i * 2 + 1]);
  master_.meter = measure(out, frames);
  tap("composition|", out, frames);
  if (listener_) listener_(out, frames);
  for (const auto& [name, unfed] : taps_) if (!unfed.fed) tap(name, nullptr, frames);
  clock_ += frames;
}

void Mixer::setListener(std::function<void(const float*, std::size_t)> listener) {
  std::lock_guard lock(mutex_);
  listener_ = std::move(listener);
}

Meter Mixer::master() const {
  std::lock_guard lock(mutex_);
  return master_.meter;
}

std::map<std::string, Meter> Mixer::layers() const {
  std::lock_guard lock(mutex_);
  std::map<std::string, Meter> meters;
  for (const auto& [id, bus] : layers_) meters[id] = bus.meter;
  return meters;
}

std::size_t Mixer::activeVoices() const {
  std::lock_guard lock(mutex_);
  return voices_.size();
}

std::uint64_t Mixer::clock() const {
  std::lock_guard lock(mutex_);
  return clock_;
}

}  // namespace prism::audio
