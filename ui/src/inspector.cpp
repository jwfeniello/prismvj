#include "inspector.h"

#include <QFormLayout>
#include <QVBoxLayout>

#include "animation_editor.h"
#include "animation_strip.h"
#include "logic/model.h"
#include "logic/registry.h"
#include "param_control.h"
#include "property_panel.h"

namespace prism::ui {

Inspector::Inspector(ProjectState& state, QWidget* parent) : QWidget(parent), state_(state) {
  setObjectName(QStringLiteral("inspector"));
  setMinimumWidth(220);
  auto* layout = new QVBoxLayout(this);
  title_ = new QLabel(tr("Layer"), this);
  title_->setObjectName(QStringLiteral("inspectorTitle"));
  QFont font = title_->font();
  font.setBold(true);
  title_->setFont(font);
  layout->addWidget(title_);
  auto* form = new QFormLayout();
  name_ = new QLineEdit(this);
  name_->setObjectName(QStringLiteral("layerName"));
  name_->setMaxLength(256);
  opacity_ = new QSlider(Qt::Horizontal, this);
  opacity_->setObjectName(QStringLiteral("layerOpacity"));
  opacity_->setRange(0, 1000);
  opacityValue_ = new QLabel(this);
  blend_ = new BlendBox(false, this);
  blend_->setObjectName(QStringLiteral("layerBlend"));
  bypass_ = new QCheckBox(tr("Bypass"), this);
  bypass_->setObjectName(QStringLiteral("layerBypass"));
  solo_ = new QCheckBox(tr("Solo"), this);
  solo_->setObjectName(QStringLiteral("layerSolo"));
  auto* opacityRow = new QHBoxLayout();
  opacityRow->addWidget(opacity_, 1);
  opacityRow->addWidget(opacityValue_);
  // "~": animate the layer's opacity (checked while it is animated).
  animateOpacity_ = new QToolButton(this);
  animateOpacity_->setObjectName(QStringLiteral("animateOpacity"));
  animateOpacity_->setText(QStringLiteral("~"));
  animateOpacity_->setCheckable(true);
  animateOpacity_->setToolTip(tr("Animate"));
  opacityRow->addWidget(animateOpacity_);
  opacityStrip_ = new AnimationStrip(state_, this);
  connect(opacityStrip_, &AnimationStrip::animatedChanged, animateOpacity_, &QToolButton::setChecked);
  connect(animateOpacity_, &QToolButton::clicked, opacityStrip_, &AnimationStrip::edit);
  form->addRow(tr("Name"), name_);
  form->addRow(tr("Opacity"), opacityRow);
  form->addRow(opacityStrip_);
  form->addRow(tr("Blend"), blend_);
  form->addRow(QString(), bypass_);
  form->addRow(QString(), solo_);
  layout->addLayout(form);
  effects_ = new EffectStack(state_, this);
  layerProperties_ = new PropertyPanel(state_, "layer", effects_->owner, this);
  layout->addWidget(layerProperties_);
  layout->addWidget(effects_);
  layerAudio_ = new AudioControls(state_, effects_->owner, this);
  layerAudio_->setObjectName(QStringLiteral("layerAudio"));
  layout->addWidget(layerAudio_);
  // The selected layer's group.
  groupSection_ = new QWidget(this);
  groupSection_->setObjectName(QStringLiteral("groupSection"));
  auto* groupLayout = new QVBoxLayout(groupSection_);
  groupLayout->setContentsMargins(0, 12, 0, 0);
  groupTitle_ = new QLabel(groupSection_);
  groupTitle_->setFont(font);
  groupLayout->addWidget(groupTitle_);
  auto* groupForm = new QFormLayout();
  groupOpacity_ = new QSlider(Qt::Horizontal, groupSection_);
  groupOpacity_->setObjectName(QStringLiteral("groupOpacity"));
  groupOpacity_->setRange(0, 1000);
  groupForm->addRow(tr("Opacity"), groupOpacity_);
  groupLayout->addLayout(groupForm);
  groupEffects_ = new EffectStack(state_, groupSection_);
  groupEffects_->setObjectName(QStringLiteral("groupEffectStack"));
  groupEffects_->owner = [this] {
    const std::string group = state_.groupOf(state_.selectedLayerId.toStdString());
    return group.empty() ? std::nullopt : std::optional("groups/" + group);
  };
  groupProperties_ = new PropertyPanel(state_, "group", groupEffects_->owner, groupSection_);
  groupLayout->addWidget(groupProperties_);
  groupLayout->addWidget(groupEffects_);
  groupAudio_ = new AudioControls(state_, groupEffects_->owner, groupSection_);
  groupAudio_->setObjectName(QStringLiteral("groupAudio"));
  groupLayout->addWidget(groupAudio_);
  layout->addWidget(groupSection_);
  connect(groupOpacity_, &QSlider::valueChanged, this, [this](int value) {
    if (!updating_) state_.setGroupValue(state_.groupOf(state_.selectedLayerId.toStdString()), "opacity", value / 1000.0);
  });
  // The selected clip.
  clipSection_ = new QWidget(this);
  clipSection_->setObjectName(QStringLiteral("clipSection"));
  auto* clipLayout = new QVBoxLayout(clipSection_);
  clipLayout->setContentsMargins(0, 12, 0, 0);
  clipTitle_ = new QLabel(clipSection_);
  clipTitle_->setObjectName(QStringLiteral("clipTitle"));
  clipTitle_->setFont(font);
  clipLayout->addWidget(clipTitle_);
  auto* clipForm = new QFormLayout();
  clipName_ = new QLineEdit(clipSection_);
  clipName_->setObjectName(QStringLiteral("clipName"));
  clipName_->setMaxLength(256);
  clipForm->addRow(tr("Name"), clipName_);
  clipLayout->addLayout(clipForm);
  clipEffects_ = new EffectStack(state_, clipSection_);
  clipEffects_->setObjectName(QStringLiteral("clipEffectStack"));
  clipEffects_->owner = [this] {
    const std::string layerId = state_.selectedLayerId.toStdString();
    return state_.clip(layerId, state_.selectedClipId) ? std::optional(state_.clipPath(layerId, state_.selectedClipId)) : std::nullopt;
  };
  clipProperties_ = new PropertyPanel(state_, "clip", clipEffects_->owner, clipSection_);
  clipLayout->addWidget(clipProperties_);
  clipLayout->addWidget(clipEffects_);
  clipAudio_ = new AudioControls(state_, clipEffects_->owner, clipSection_, "volume", 4);
  clipAudio_->setObjectName(QStringLiteral("clipAudio"));
  clipLayout->addWidget(clipAudio_);
  layout->addWidget(clipSection_);
  connect(clipName_, &QLineEdit::editingFinished, this, [this] {
    if (updating_ || !state_.clip(state_.selectedLayerId.toStdString(), state_.selectedClipId)) return;
    state_.setClipValue(state_.selectedLayerId.toStdString(), state_.selectedClipId, "name", clipName_->text().toStdString());
  });
  // The composition: its video effects and the master sound.
  compositionSection_ = new QWidget(this);
  compositionSection_->setObjectName(QStringLiteral("compositionSection"));
  auto* compositionLayout = new QVBoxLayout(compositionSection_);
  compositionLayout->setContentsMargins(0, 12, 0, 0);
  auto* compositionTitle = new QLabel(tr("Composition"), compositionSection_);
  compositionTitle->setFont(font);
  compositionLayout->addWidget(compositionTitle);
  const auto composition = [] { return std::optional(std::string()); };
  compositionEffects_ = new EffectStack(state_, compositionSection_);
  compositionEffects_->setObjectName(QStringLiteral("compositionEffectStack"));
  compositionEffects_->owner = composition;
  compositionProperties_ = new PropertyPanel(state_, "composition", composition, compositionSection_);
  compositionLayout->addWidget(compositionProperties_);
  compositionLayout->addWidget(compositionEffects_);
  compositionAudio_ = new AudioControls(state_, composition, compositionSection_, "masterVolume", 4);
  compositionAudio_->setObjectName(QStringLiteral("compositionAudio"));
  compositionLayout->addWidget(compositionAudio_);
  layout->addWidget(compositionSection_);
  layout->addStretch(1);

  connect(name_, &QLineEdit::editingFinished, this, [this] { set("name", name_->text().toStdString()); });
  connect(opacity_, &QSlider::valueChanged, this, [this](int value) {
    opacityValue_->setText(QString::number(value / 10.0, 'f', 1) + QLatin1Char('%'));
    set("opacity", value / 1000.0);
  });
  connect(blend_, &QComboBox::currentIndexChanged, this, [this](int) { set("blend", blend_->currentData().toString().toStdString()); });
  connect(bypass_, &QCheckBox::toggled, this, [this](bool on) { set("bypass", on); });
  connect(solo_, &QCheckBox::toggled, this, [this](bool on) { set("solo", on); });
  refresh();
}

void Inspector::set(const std::string& key, const json::Value& value) {
  if (updating_ || state_.selectedLayerId.isEmpty()) return;
  state_.setLayerValue(state_.selectedLayerId.toStdString(), key, value);
}

void Inspector::refreshGroup() {
  updating_ = true;
  const json::Value* group = state_.group(state_.groupOf(state_.selectedLayerId.toStdString()));
  groupSection_->setVisible(group != nullptr);
  const json::Value* name = group ? group->find("name") : nullptr;
  groupTitle_->setText(tr("Group: %1").arg(name && name->isString() ? QString::fromStdString(name->asString()) : QString()));
  const json::Value* opacity = group ? group->find("opacity") : nullptr;
  groupOpacity_->setValue(static_cast<int>((opacity && opacity->isNumber() ? opacity->asNumber() : 1) * 1000 + 0.5));
  updating_ = false;
  groupProperties_->refresh();
  groupEffects_->refresh();
  groupAudio_->refresh();
  groupAudio_->effects()->refresh();
}

void Inspector::refreshClip() {
  updating_ = true;
  const json::Value* clip = state_.clip(state_.selectedLayerId.toStdString(), state_.selectedClipId);
  clipSection_->setVisible(clip != nullptr);
  const json::Value* name = clip ? clip->find("name") : nullptr;
  clipTitle_->setText(tr("Clip: %1").arg(name && name->isString() ? QString::fromStdString(name->asString()) : QString()));
  clipName_->setText(name && name->isString() ? QString::fromStdString(name->asString()) : QString());
  updating_ = false;
  clipProperties_->refresh();
  clipEffects_->refresh();
  clipAudio_->refresh();
  clipAudio_->effects()->refresh();
}

void Inspector::refreshComposition() {
  compositionProperties_->refresh();
  compositionEffects_->refresh();
  compositionAudio_->refresh();
  compositionAudio_->effects()->refresh();
}

std::vector<EffectStack*> Inspector::stacks() const {
  return {effects_, groupEffects_, clipEffects_, compositionEffects_, layerAudio_->effects(), groupAudio_->effects(), clipAudio_->effects(), compositionAudio_->effects()};
}

void Inspector::refresh() {
  updating_ = true;
  const json::Value* layer = state_.layer(state_.selectedLayerId.toStdString());
  // The composition can be edited without a layer.
  for (QWidget* child : findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) if (child != compositionSection_) child->setEnabled(layer != nullptr);
  layerAudio_->refresh();
  compositionAudio_->refresh();
  auto text = [&](const char* key) { const json::Value* v = layer ? layer->find(key) : nullptr; return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); };
  auto number = [&](const char* key, double fallback) { const json::Value* v = layer ? layer->find(key) : nullptr; return v && v->isNumber() ? v->asNumber() : fallback; };
  auto flag = [&](const char* key) { const json::Value* v = layer ? layer->find(key) : nullptr; return v && v->isBool() && v->asBool(); };
  title_->setText(layer ? text("name") : tr("No layer selected"));
  name_->setText(text("name"));
  const int opacity = static_cast<int>(number("opacity", 1) * 1000 + 0.5);
  opacity_->setValue(opacity);
  opacityValue_->setText(QString::number(opacity / 10.0, 'f', 1) + QLatin1Char('%'));
  blend_->setMode(text("blend"));
  layerProperties_->refresh();
  bypass_->setChecked(flag("bypass"));
  if (layer) opacityStrip_->setTarget(ProjectState::layerPath(state_.selectedLayerId.toStdString()), "opacity", logic::ownerParam("layer", *layer, "opacity"), QStringLiteral("layer"));
  else opacityStrip_->setTarget({}, {}, {}, {});
  animateOpacity_->setChecked(layer && state_.animation(ProjectState::layerPath(state_.selectedLayerId.toStdString()), "opacity"));
  solo_->setChecked(flag("solo"));
  updating_ = false;
}

}  // namespace prism::ui
