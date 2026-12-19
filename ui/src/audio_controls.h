// The sound of one owner (the composition, a group, a layer or a clip):
// volume, pan and its audio effects. Values go out as patches.
#pragma once

#include <QLabel>
#include <QSlider>
#include <QWidget>

#include <functional>
#include <optional>
#include <string>

#include "effect_stack.h"
#include "level_meter.h"
#include "project_state.h"

namespace prism::ui {

class AudioControls : public QWidget {
  Q_OBJECT

 public:
  using Owner = std::function<std::optional<std::string>()>;
  // volumeKey: "volume", or "masterVolume" for the composition. maximum: the
  // loudest the owner goes, as a gain.
  AudioControls(ProjectState& state, Owner owner, QWidget* parent = nullptr, const std::string& volumeKey = "volume", double maximum = 1);
  // The level meter under the sliders, shown on first use.
  LevelMeter* meter();
  void refresh();  // the sliders; effects()->refresh() rebuilds the stack

  QSlider* volume() const { return volume_; }
  QSlider* pan() const { return pan_; }
  EffectStack* effects() const { return effects_; }

 private:
  void label();
  ProjectState& state_;
  Owner owner_;
  std::string volumeKey_;
  QSlider *volume_, *pan_;
  QLabel *volumeValue_, *panValue_;
  EffectStack* effects_;
  LevelMeter* meter_;
  bool updating_ = false;
};

}  // namespace prism::ui
