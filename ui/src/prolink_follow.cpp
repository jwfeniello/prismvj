#include "prolink_follow.h"

#include <algorithm>
#include <cmath>

#include "logic/track_triggers.h"

namespace prism::ui {

namespace {
double num(const json::Value* v, double fallback = 0) { return v && v->isNumber() ? v->asNumber() : fallback; }
bool flag(const json::Value* v) { return v && v->isBool() && v->asBool(); }
std::string str(const json::Value* v) { return v && v->isString() ? v->asString() : std::string(); }
}  // namespace

std::string ProLinkFollow::layerOf(const ProjectState& state, const std::string& clipId) {
  for (const json::Value* layer : state.layersTopDown()) {
    const std::string id = str(layer->find("id"));
    if (!state.deckOf(id, clipId).empty()) return id;
  }
  return {};
}

void ProLinkFollow::setSnapshot(const json::Value& snapshot, double now) {
  const bool running = flag(snapshot.find("running"));
  if (!running) { if (running_) stop(); return; }
  running_ = true;
  const json::Value* players = snapshot.find("players");
  players_ = players && players->isArray() ? *players : json::Value(json::Array{});
  at_ = now;
}

void ProLinkFollow::beat(const json::Value& beat, double now) {
  const double inBar = num(beat.find("beatInBar"));
  if (running_ && tempo && flag(beat.find("master")) && inBar >= 1 && inBar <= 4) state_.syncBeat(inBar - 1, now);
}

void ProLinkFollow::drop(const std::string& triggerId) {
  const auto found = live_.find(triggerId);
  if (found == live_.end()) return;
  state_.setExternalRate(found->second.layerId, std::nullopt);
  live_.erase(found);
}

void ProLinkFollow::stop() {
  for (const auto& [id, live] : live_) state_.setExternalRate(live.layerId, std::nullopt);
  live_.clear();
  players_ = json::Value();
  running_ = false;
}

void ProLinkFollow::update(double now) {
  if (!running_ || !players_.isArray()) return;
  const double elapsed = std::clamp(now - at_, 0.0, 1.0);
  const json::Array& players = players_.asArray();
  if (tempo)
    for (const json::Value& player : players) {
      const double bpm = num(player.find("bpm"));
      if (!flag(player.find("master")) || bpm <= 0) continue;
      if (std::abs(bpm - num(state_.project().find("bpm"))) > 0.005) {
        state_.setCompositionValue("bpm", std::clamp(std::round(bpm * 100) / 100, 20.0, 300.0));
        state_.amendHistory();
      }
      break;
    }
  const json::Value* rules = state_.project().find("trackTriggers");
  const json::Array list = rules && rules->isArray() ? rules->asArray() : json::Array{};
  for (auto it = live_.begin(); it != live_.end();) {  // removed, or another project
    const std::string id = it->first;
    ++it;
    if (std::none_of(list.begin(), list.end(), [&](const json::Value& rule) { return str(rule.find("id")) == id; })) drop(id);
  }
  for (const json::Value& rule : list) {
    const std::string id = str(rule.find("id")), clipId = str(rule.find("clipId")), layerId = layerOf(state_, clipId);
    if (layerId.empty()) { drop(id); continue; }
    const json::Value* clip = state_.clip(layerId, clipId);
    if (!clip) { drop(id); continue; }
    const auto match = logic::playerFor(rule, players_, requireOnAir);
    const bool sync = flag(rule.find("sync"));
    // Where the clip should be; a jump only when it is off by more than a frame of film.
    const auto follow = [&](const json::Value& player, double rate, double ahead) {
      const json::Value state = state_.layerState(layerId);
      if (!state.isObject() || str(state.find("clipId")) != clipId) return;
      state_.setExternalRate(layerId, rate);
      const double target = logic::clipPosition(rule, player, *clip, ahead);
      if (std::abs(target - num(state.find("position"))) * num(clip->find("duration"), 1) > 1.0 / 30) state_.seek(layerId, target);
    };
    if (match && match->second) {
      const json::Value& player = players[match->first];
      const std::string key = json::serialize(json::Array{json::Value(num(player.find("number"))), json::Value(num(player.find("trackId")))});
      if (const auto active = live_.find(id); active == live_.end() || active->second.key != key) {
        drop(id);
        live_[id] = {key, layerId};
        state_.trigger(layerId, clipId, now, "prolink");
      }
      if (sync) follow(player, 1 + num(player.find("pitch")) / 100, elapsed);
    } else if (live_.count(id)) {
      // Paused or cued with the track still loaded: the picture stands there too.
      if (match && !requireOnAir && sync) { follow(players[match->first], 0, 0); continue; }
      drop(id);
      if (const json::Value* ends = rule.find("stopWithTrack"); (!ends || flag(ends)) && state_.activeClip(layerId) == clipId) state_.stopLayer(layerId);
    }
  }
}

}  // namespace prism::ui
