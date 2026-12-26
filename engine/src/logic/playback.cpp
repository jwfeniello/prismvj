#include "logic/playback.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace prism::logic {

namespace {
double numberOf(const json::Value& object, const char* key, double fallback) {
  const json::Value* value = object.find(key);
  return value && value->isNumber() && std::isfinite(value->asNumber()) ? value->asNumber() : fallback;
}
double modulo(double value, double range) {
  const double rest = std::fmod(value, range);
  return rest < 0 ? rest + range : rest;
}
}  // namespace

json::Value advanceVoices(const json::Value& voices, double seconds) {
  if (!voices.isArray() || !std::isfinite(seconds) || seconds == 0) return voices;
  json::Array out;
  out.reserve(voices.asArray().size());
  for (const json::Value& voice : voices.asArray()) {
    const json::Value* play = voice.isObject() ? voice.find("play") : nullptr;
    if (!play || !play->isObject()) { out.push_back(voice); continue; }
    json::Object next = voice.asObject();
    const double length = std::max(1e-6, numberOf(*play, "length", 1)), from = numberOf(*play, "from", 0), to = numberOf(*play, "to", 1);
    const double span = std::max(1e-6, to - from), position = numberOf(voice, "position", 0);
    const double direction = numberOf(voice, "direction", 1) < 0 ? -1 : 1, travel = seconds * numberOf(voice, "rate", 0) / length;
    const json::Value* endValue = play->find("end");
    const std::string end = endValue && endValue->isString() ? endValue->asString() : "";
    double at = position;
    if (travel != 0 && end != "hold") {
      const double moved = position - from + travel * direction;
      // A frame from just before the message must not turn a clip that starts into one that ends.
      if (seconds < 0) at = moved >= 0 && moved <= span ? from + moved : position;
      else if (end == "stop") at = from + std::clamp(moved, 0.0, span);
      else if (end == "bounce") {
        const double phase = modulo((direction > 0 ? position - from : 2 * span - (position - from)) + travel, 2 * span);
        at = from + (phase <= span ? phase : 2 * span - phase);
        next["direction"] = phase < span ? 1.0 : -1.0;
      } else at = from + (moved >= 0 && moved < span ? moved : modulo(moved, span));
    }
    if (at != position) {
      next["position"] = at;
      next["time"] = at * length;
    }
    // A transition goes on as well.
    const double fade = numberOf(*play, "fade", 0);
    if (const json::Value* progress = voice.find("transitionProgress"); progress && progress->isNumber() && fade > 0) {
      const double done = std::clamp(progress->asNumber() + seconds / fade, 0.0, 1.0);
      const json::Value* incoming = voice.find("transitionIncoming");
      next["transitionProgress"] = done;
      next["weight"] = incoming && incoming->isBool() && incoming->asBool() ? done : 1 - done;
    }
    out.push_back(std::move(next));
  }
  return out;
}

}  // namespace prism::logic
