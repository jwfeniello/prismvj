// The inspector: the selected layer, its group, the selected clip and the
// composition, each with its settings (property_panel.h), effects and sound.
#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QSlider>
#include <QToolButton>
#include <QWidget>

#include <vector>

#include "audio_controls.h"
#include "effect_stack.h"
#include "project_state.h"

namespace prism::ui {

class BlendBox;
class PropertyPanel;

class Inspector : public QWidget {
  Q_OBJECT

 public:
  explicit Inspector(ProjectState& state, QWidget* parent = nullptr);
  // Shows the values of state.selectedLayerId (not the effect stack: its
  // controls are rebuilt only when the layer changes, see effects()->refresh()).
  void refresh();
  EffectStack* effects() const { return effects_; }
  // The selected clip: its name and its own effect stack.
  EffectStack* clipEffects() const { return clipEffects_; }
  QLineEdit* clipName() const { return clipName_; }
  QWidget* clipSection() const { return clipSection_; }
  void refreshClip();
  // The selected layer's group: its opacity and its own effect stack.
  QWidget* groupSection() const { return groupSection_; }
  QSlider* groupOpacity() const { return groupOpacity_; }
  EffectStack* groupEffects() const { return groupEffects_; }
  void refreshGroup();
  // Volume, pan and audio effects of the layer, its group, the clip and the
  // composition, and the composition's own video effects.
  AudioControls* layerAudio() const { return layerAudio_; }
  AudioControls* groupAudio() const { return groupAudio_; }
  AudioControls* clipAudio() const { return clipAudio_; }
  AudioControls* compositionAudio() const { return compositionAudio_; }
  EffectStack* compositionEffects() const { return compositionEffects_; }
  void refreshComposition();
  // Every stack, for problems to report.
  std::vector<EffectStack*> stacks() const;

  QSlider* opacity() const { return opacity_; }
  BlendBox* blend() const { return blend_; }
  // Playback, mixing, transform and dashboard settings.
  PropertyPanel* layerProperties() const { return layerProperties_; }
  PropertyPanel* groupProperties() const { return groupProperties_; }
  PropertyPanel* clipProperties() const { return clipProperties_; }
  PropertyPanel* compositionProperties() const { return compositionProperties_; }
  QCheckBox* bypass() const { return bypass_; }
  QLineEdit* name() const { return name_; }
  QToolButton* animateOpacity() const { return animateOpacity_; }
  class AnimationStrip* opacityStrip() const { return opacityStrip_; }

 private:
  void set(const std::string& key, const json::Value& value);
  ProjectState& state_;
  QLabel* title_;
  QLineEdit* name_;
  QSlider* opacity_;
  QLabel* opacityValue_;
  QToolButton* animateOpacity_;
  AnimationStrip* opacityStrip_;
  BlendBox* blend_;
  PropertyPanel *layerProperties_, *groupProperties_, *clipProperties_, *compositionProperties_;
  QCheckBox* bypass_;
  QCheckBox* solo_;
  EffectStack* effects_;
  QWidget* clipSection_;
  QLabel* clipTitle_;
  QLineEdit* clipName_;
  EffectStack* clipEffects_;
  QWidget* groupSection_;
  QLabel* groupTitle_;
  QSlider* groupOpacity_;
  EffectStack* groupEffects_;
  AudioControls *layerAudio_, *groupAudio_, *clipAudio_, *compositionAudio_;
  QWidget* compositionSection_;
  EffectStack* compositionEffects_;
  bool updating_ = false;
};

}  // namespace prism::ui
