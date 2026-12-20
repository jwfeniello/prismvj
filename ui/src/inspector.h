// The inspectors: on the left the composition, the selected layer and its
// group behind tabs, on the right the selected clip, each with its settings
// (property_panel.h), sound and effects. Effects dropped on a panel go to its
// owner.
#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QSlider>
#include <QSplitter>
#include <QTabBar>
#include <QToolButton>
#include <QWidget>

#include <vector>

#include "audio_controls.h"
#include "effect_stack.h"
#include "project_state.h"

class QScrollArea;
class QStackedWidget;

namespace prism::ui {

class AnimationStrip;
class BlendBox;
class NumberField;
class PanelTitle;
class PropertyPanel;

class Inspector : public QWidget {
  Q_OBJECT

 public:
  enum Tab { Composition, Layer, Group };

  explicit Inspector(ProjectState& state, QWidget* parent = nullptr);
  QWidget* contextPanel() const { return context_; }
  QWidget* clipPanel() const { return clip_; }
  QSplitter* splitter() const { return split_; }
  QTabBar* tabs() const { return tabs_; }
  void showTab(Tab tab) { tabs_->setCurrentIndex(tab); }

  // Shows the values of state.selectedLayerId (not the effect stack: its
  // controls are rebuilt only when the layer changes, see effects()->refresh()).
  void refresh();
  EffectStack* effects() const { return effects_; }
  // The selected clip: its name and its own effect stack.
  EffectStack* clipEffects() const { return clipEffects_; }
  QLineEdit* clipName() const { return clipName_; }
  QWidget* clipSection() const { return clipSection_; }
  void refreshClip();
  // The clip's picture, behind its name.
  void setClipPicture(const QImage& picture);
  // The selected layer's group: its opacity and its own effect stack.
  QWidget* groupSection() const { return groupSection_; }
  QSlider* groupOpacity() const;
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

  QSlider* opacity() const;
  BlendBox* blend() const { return blend_; }
  // Playback, mixing, transform and dashboard settings.
  PropertyPanel* layerProperties() const { return layerProperties_; }
  PropertyPanel* groupProperties() const { return groupProperties_; }
  PropertyPanel* clipProperties() const { return clipProperties_; }
  PropertyPanel* compositionProperties() const { return compositionProperties_; }
  QCheckBox* bypass() const { return bypass_; }
  QLineEdit* name() const { return name_; }
  QToolButton* animateOpacity() const { return animateOpacity_; }
  AnimationStrip* opacityStrip() const { return opacityStrip_; }
  // The gear menus of the panels.
  QToolButton* clipMenuButton() const;
  QToolButton* layerMenuButton() const;
  QToolButton* compositionMenuButton() const;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  // One owner's page: a title over its settings, effects and the drop hint.
  void page(QWidget* body, PanelTitle* title, PropertyPanel* properties, EffectStack* effects);
  QScrollArea* scroll(QWidget* body, const QString& name);
  void set(const std::string& key, const json::Value& value);

  ProjectState& state_;
  QSplitter* split_;
  QWidget *context_, *clip_;
  QTabBar* tabs_;
  QStackedWidget *pages_, *clipPages_;
  PanelTitle *compositionTitle_, *layerTitle_, *groupTitle_, *clipTitle_;
  QLabel* noGroup_;
  QLineEdit* name_;
  NumberField* opacity_;
  QToolButton* animateOpacity_;
  AnimationStrip* opacityStrip_;
  BlendBox* blend_;
  PropertyPanel *layerProperties_, *groupProperties_, *clipProperties_, *compositionProperties_;
  QCheckBox* bypass_;
  QCheckBox* solo_;
  EffectStack* effects_;
  QWidget *layerSection_, *clipSection_ = nullptr, *groupSection_, *compositionSection_;
  QLineEdit* clipName_;
  EffectStack* clipEffects_;
  NumberField* groupOpacity_;
  EffectStack* groupEffects_;
  AudioControls *layerAudio_, *groupAudio_, *clipAudio_, *compositionAudio_;
  EffectStack* compositionEffects_;
  bool updating_ = false;
};

}  // namespace prism::ui
