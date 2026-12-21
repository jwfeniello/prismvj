// Parameter animation (docs/cpp-port-plan.md, milestone 2A): ports of
// reference/animation.js (foldPhase, shapeValue, outputValue, bandLevel,
// createAnimation, Animator), reference/automation.js (applyAnimations),
// writeOwner from reference/params.js and the dashboard operations of
// reference/dashboard.js. Animation state is keyed by a caller-chosen id (the
// JavaScript Animator keys it by object identity).
#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "protocol/json.h"

namespace prism::logic {

struct Folded { double phase; double cycle; };
Folded foldPhase(const json::Value& animation, double travel);
double shapeValue(const json::Value& animation, double phase, double cycle);
json::Value outputValue(const json::Value& animation, double normalized);
double bandLevel(const std::vector<double>* spectrum, double lo, double hi);
json::Value createAnimation(const json::Value* mode, const json::Value* param);
bool writeOwner(const std::string& scope, json::Value& owner, const std::string& key, const json::Value& value);

class Animator {
 public:
  struct Context {
    double dt = 0;
    std::optional<double> beat, clipPosition;
    json::Value dial;                      // the dial's value (null: none)
    const std::vector<double>* spectrum = nullptr;
  };
  json::Value evaluate(int id, const json::Value& animation, const Context& context);
  void reset(int id) { states_.erase(id); }
  double phase(int id) const { const auto s = states_.find(id); return s != states_.end() && s->second.phase ? *s->second.phase : 0; }
  double level(int id) const { const auto s = states_.find(id); return s != states_.end() ? s->second.level : 0; }

 private:
  struct State {
    double travel = 0, level = 0;
    std::optional<double> phase, rate;
    struct Origin { double beat, travel; };
    std::optional<Origin> beatOrigin;
  };
  std::map<int, State> states_;
};

// applyAnimations(): every animation on the composition, groups, layers, the
// playing clips (`frames`: [{ clipId, layerId, position, transitionIncoming }])
// and their effects, written into `project`. Animations carry their state id
// as "$animation". Spectra are looked up as "<source>|<id>".
struct Spectra {
  std::map<std::string, std::vector<double>> bands;
};
// The "<source>|<id>" keys applyAnimations will ask for.
std::vector<std::pair<std::string, std::string>> animationSpectrumRequests(const json::Value& project, const json::Value& frames);
int applyAnimations(json::Value& project, const json::Value& frames, Animator& animator, double dt, double beat, const Spectra& spectra);

// assignDashboard / moveDashboard / syncDashboard on a target object.
bool assignDashboard(json::Value& target, const std::string& scope, const json::Value& index, const json::Value& key);
bool moveDashboard(json::Value& target, const std::string& scope, const json::Value& index, const json::Value& value);
void syncDashboard(json::Value& target, const std::string& scope, const json::Value& key);

}  // namespace prism::logic
