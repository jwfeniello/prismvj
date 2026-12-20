#include "inspector.h"

#include <QDragEnterEvent>
#include <QHBoxLayout>
#include <QMimeData>
#include <QScrollArea>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "animation_strip.h"
#include "clip_grid.h"
#include "logic/model.h"
#include "logic/registry.h"
#include "param_control.h"
#include "property_panel.h"
#include "rows.h"
#include "theme.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }

QTabBar* tabBar(const QStringList& names, QWidget* parent) {
  auto* out = new QTabBar(parent);
  out->setExpanding(true);
  out->setUsesScrollButtons(false);
  out->setDrawBase(false);
  out->setFixedHeight(21);
  out->setFocusPolicy(Qt::NoFocus);
  for (const QString& name : names) out->addTab(name);
  return out;
}

QLabel* hint(const QString& text, QWidget* parent) {
  auto* out = new QLabel(text, parent);
  out->setAlignment(Qt::AlignCenter);
  out->setWordWrap(true);
  out->setMargin(20);
  QPalette faded = out->palette();
  faded.setColor(QPalette::WindowText, theme::kMuted);
  out->setPalette(faded);
  return out;
}
}  // namespace

Inspector::Inspector(ProjectState& state, QWidget* parent) : QWidget(parent), state_(state) {
  setObjectName(QStringLiteral("inspector"));
  auto* both = new QHBoxLayout(this);
  both->setContentsMargins(0, 0, 0, 0);
  split_ = new QSplitter(Qt::Horizontal, this);
  split_->setObjectName(QStringLiteral("inspectorSplitter"));
  split_->setChildrenCollapsible(false);
  both->addWidget(split_);
  const auto panel = [this](const QString& name) {
    auto* out = new QWidget(split_);
    out->setObjectName(name);
    out->setMinimumWidth(230);
    auto* layout = new QVBoxLayout(out);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(1);
    split_->addWidget(out);
    return out;
  };
  context_ = panel(QStringLiteral("contextPanel"));
  clip_ = panel(QStringLiteral("clipPanel"));
  split_->setStretchFactor(0, 3);
  split_->setStretchFactor(1, 4);

  tabs_ = tabBar({tr("Composition"), tr("Layer"), tr("Group")}, context_);
  tabs_->setObjectName(QStringLiteral("inspectorTabs"));
  pages_ = new QStackedWidget(context_);
  context_->layout()->addWidget(tabs_);
  context_->layout()->addWidget(pages_);
  connect(tabs_, &QTabBar::currentChanged, pages_, &QStackedWidget::setCurrentIndex);

  // The composition.
  const auto composition = [] { return std::optional(std::string()); };
  compositionSection_ = new QWidget;
  compositionSection_->setObjectName(QStringLiteral("compositionSection"));
  compositionEffects_ = new EffectStack(state_, compositionSection_);
  compositionEffects_->setObjectName(QStringLiteral("compositionEffectStack"));
  compositionEffects_->owner = composition;
  compositionAudio_ = new AudioControls(state_, composition, compositionSection_, "masterVolume", 4);
  compositionAudio_->setObjectName(QStringLiteral("compositionAudio"));
  compositionProperties_ = new PropertyPanel(state_, "composition", composition, compositionSection_);
  compositionTitle_ = new PanelTitle(nullptr, compositionSection_);
  page(compositionSection_, compositionTitle_, compositionProperties_, compositionEffects_);
  compositionProperties_->embed(compositionAudio_);
  pages_->addWidget(scroll(compositionSection_, QStringLiteral("inspectorScroll")));

  // The selected layer.
  layerSection_ = new QWidget;
  layerSection_->setObjectName(QStringLiteral("layerSection"));
  name_ = new QLineEdit(layerSection_);
  name_->setObjectName(QStringLiteral("layerName"));
  name_->setMaxLength(256);
  effects_ = new EffectStack(state_, layerSection_);
  auto* video = new Rows(layerSection_);
  opacity_ = new NumberField(0, 1, 3, video);
  opacity_->setPercent(true);
  opacity_->slider()->setObjectName(QStringLiteral("layerOpacity"));
  blend_ = new BlendBox(false, video);
  blend_->setObjectName(QStringLiteral("layerBlend"));
  bypass_ = new QCheckBox(tr("Bypass"), video);
  bypass_->setObjectName(QStringLiteral("layerBypass"));
  solo_ = new QCheckBox(tr("Solo"), video);
  solo_->setObjectName(QStringLiteral("layerSolo"));
  // "~": animate the layer's opacity (checked while it is animated).
  animateOpacity_ = new QToolButton(video);
  animateOpacity_->setObjectName(QStringLiteral("animateOpacity"));
  animateOpacity_->setText(QStringLiteral("~"));
  animateOpacity_->setCheckable(true);
  animateOpacity_->setAutoRaise(true);
  animateOpacity_->setFixedSize(17, 17);
  animateOpacity_->setToolTip(tr("Animate"));
  // The strip lies under the slider while the opacity is animated.
  auto* opacityBlock = new QWidget(video);
  auto* opacityLayout = new QVBoxLayout(opacityBlock);
  opacityLayout->setContentsMargins(0, 0, 0, 0);
  opacityLayout->setSpacing(0);
  auto* opacityRow = new QHBoxLayout();
  opacityRow->setSpacing(3);
  opacityRow->addWidget(opacity_, 1);
  opacityRow->addWidget(animateOpacity_);
  opacityLayout->addLayout(opacityRow);
  opacityStrip_ = new AnimationStrip(state_, opacityBlock);
  opacityLayout->addWidget(opacityStrip_);
  connect(opacityStrip_, &AnimationStrip::animatedChanged, animateOpacity_, &QToolButton::setChecked);
  connect(animateOpacity_, &QToolButton::clicked, opacityStrip_, &AnimationStrip::edit);
  auto* shown = new QHBoxLayout();
  shown->setSpacing(14);
  shown->addWidget(bypass_);
  shown->addWidget(solo_);
  shown->addStretch(1);
  video->addRow(tr("Opacity"), opacityBlock);
  video->addRow(tr("Blend Mode"), blend_);
  video->addRow(QString(), shown);
  layerProperties_ = new PropertyPanel(state_, "layer", effects_->owner, layerSection_);
  layerAudio_ = new AudioControls(state_, effects_->owner, layerSection_);
  layerAudio_->setObjectName(QStringLiteral("layerAudio"));
  layerTitle_ = new PanelTitle(name_, layerSection_);
  page(layerSection_, layerTitle_, layerProperties_, effects_);
  layerProperties_->embed(layerAudio_, video);
  pages_->addWidget(scroll(layerSection_, QStringLiteral("layerScroll")));

  // The selected layer's group.
  auto* groupPage = new QWidget;
  auto* groupPageLayout = new QVBoxLayout(groupPage);
  groupPageLayout->setContentsMargins(0, 0, 0, 0);
  groupPageLayout->setSpacing(0);
  noGroup_ = hint(tr("The selected layer is in no group.\n\nRight-click a layer's name and choose New group."), groupPage);
  groupPageLayout->addWidget(noGroup_);
  groupSection_ = new QWidget(groupPage);
  groupSection_->setObjectName(QStringLiteral("groupSection"));
  groupPageLayout->addWidget(groupSection_, 1);
  groupEffects_ = new EffectStack(state_, groupSection_);
  groupEffects_->setObjectName(QStringLiteral("groupEffectStack"));
  groupEffects_->owner = [this] {
    const std::string group = state_.groupOf(state_.selectedLayerId.toStdString());
    return group.empty() ? std::nullopt : std::optional("groups/" + group);
  };
  auto* groupVideo = new Rows(groupSection_);
  groupOpacity_ = new NumberField(0, 1, 3, groupVideo);
  groupOpacity_->setPercent(true);
  groupOpacity_->slider()->setObjectName(QStringLiteral("groupOpacity"));
  groupVideo->addRow(tr("Opacity"), groupOpacity_);
  groupProperties_ = new PropertyPanel(state_, "group", groupEffects_->owner, groupSection_);
  groupAudio_ = new AudioControls(state_, groupEffects_->owner, groupSection_);
  groupAudio_->setObjectName(QStringLiteral("groupAudio"));
  groupTitle_ = new PanelTitle(nullptr, groupSection_);
  groupTitle_->menuButton()->hide();
  page(groupSection_, groupTitle_, groupProperties_, groupEffects_);
  groupProperties_->embed(groupAudio_, groupVideo);
  pages_->addWidget(scroll(groupPage, QStringLiteral("groupScroll")));
  connect(groupOpacity_, &NumberField::changed, this, [this](double value) {
    if (!updating_) state_.setGroupValue(state_.groupOf(state_.selectedLayerId.toStdString()), "opacity", value);
  });

  // The selected clip.
  clipPages_ = new QStackedWidget(clip_);
  clip_->layout()->addWidget(tabBar({tr("Clip")}, clip_));
  clip_->layout()->addWidget(clipPages_);
  clipPages_->addWidget(hint(tr("No clip is selected.\n\nClick a clip's name to select it without triggering it."), clipPages_));
  clipSection_ = new QWidget;
  clipSection_->setObjectName(QStringLiteral("clipSection"));
  clipName_ = new QLineEdit(clipSection_);
  clipName_->setObjectName(QStringLiteral("clipName"));
  clipName_->setMaxLength(256);
  clipEffects_ = new EffectStack(state_, clipSection_);
  clipEffects_->setObjectName(QStringLiteral("clipEffectStack"));
  clipEffects_->owner = [this] {
    const std::string layerId = state_.selectedLayerId.toStdString();
    return state_.clip(layerId, state_.selectedClipId) ? std::optional(state_.clipPath(layerId, state_.selectedClipId)) : std::nullopt;
  };
  clipProperties_ = new PropertyPanel(state_, "clip", clipEffects_->owner, clipSection_);
  clipAudio_ = new AudioControls(state_, clipEffects_->owner, clipSection_, "volume", 4);
  clipAudio_->setObjectName(QStringLiteral("clipAudio"));
  clipTitle_ = new PanelTitle(clipName_, clipSection_);
  page(clipSection_, clipTitle_, clipProperties_, clipEffects_);
  clipProperties_->embed(clipAudio_);
  clipPages_->addWidget(scroll(clipSection_, QStringLiteral("clipScroll")));
  connect(clipName_, &QLineEdit::editingFinished, this, [this] {
    if (updating_ || !state_.clip(state_.selectedLayerId.toStdString(), state_.selectedClipId)) return;
    state_.setClipValue(state_.selectedLayerId.toStdString(), state_.selectedClipId, "name", clipName_->text().toStdString());
  });

  connect(name_, &QLineEdit::editingFinished, this, [this] { set("name", name_->text().toStdString()); });
  connect(opacity_, &NumberField::changed, this, [this](double value) { set("opacity", value); });
  connect(blend_, &QComboBox::currentIndexChanged, this, [this](int) { set("blend", blend_->currentData().toString().toStdString()); });
  connect(bypass_, &QCheckBox::toggled, this, [this](bool on) { set("bypass", on); });
  connect(solo_, &QCheckBox::toggled, this, [this](bool on) { set("solo", on); });
  for (QWidget* target : {compositionSection_, layerSection_, groupSection_, clipSection_}) {
    target->setAcceptDrops(true);
    target->installEventFilter(this);
  }
  refresh();
}

QScrollArea* Inspector::scroll(QWidget* body, const QString& name) {
  auto* out = new QScrollArea(this);
  out->setObjectName(name);
  out->setWidgetResizable(true);
  out->setFrameShape(QFrame::NoFrame);
  out->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  QPalette dark = out->palette();
  dark.setColor(QPalette::Window, theme::kPanel);
  out->setPalette(dark);
  body->setMinimumWidth(200);  // long names are cut rather than scrolled to
  out->setWidget(body);
  return out;
}

void Inspector::page(QWidget* body, PanelTitle* title, PropertyPanel* properties, EffectStack* effects) {
  auto* layout = new QVBoxLayout(body);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(title);
  layout->addWidget(properties);
  layout->addWidget(effects);
  auto* drop = new DropHint(tr("Drop effect here."), body);
  connect(drop, &DropHint::clicked, this, [effects] { effects->chooseEffect(); });
  layout->addWidget(drop, 1);
}

QSlider* Inspector::opacity() const { return opacity_->slider(); }
QSlider* Inspector::groupOpacity() const { return groupOpacity_->slider(); }
QToolButton* Inspector::clipMenuButton() const { return clipTitle_->menuButton(); }
QToolButton* Inspector::layerMenuButton() const { return layerTitle_->menuButton(); }
QToolButton* Inspector::compositionMenuButton() const { return compositionTitle_->menuButton(); }
void Inspector::setClipPicture(const QImage& picture) { clipTitle_->setPicture(picture); }

bool Inspector::eventFilter(QObject* watched, QEvent* event) {
  const auto type = event->type();
  if (type != QEvent::DragEnter && type != QEvent::DragMove && type != QEvent::Drop) return QWidget::eventFilter(watched, event);
  auto* drop = static_cast<QDropEvent*>(event);
  if (!drop->mimeData()->hasFormat(QLatin1String(ClipGrid::kEffectMime))) return QWidget::eventFilter(watched, event);
  drop->acceptProposedAction();
  if (type != QEvent::Drop) return true;
  const QString what = QString::fromUtf8(drop->mimeData()->data(QLatin1String(ClipGrid::kEffectMime)));
  const bool audio = what.startsWith(QLatin1String("audio:"));
  AudioControls* sound = watched == compositionSection_ ? compositionAudio_ : watched == layerSection_ ? layerAudio_ : watched == groupSection_ ? groupAudio_ : clipAudio_;
  EffectStack* video = watched == compositionSection_ ? compositionEffects_ : watched == layerSection_ ? effects_ : watched == groupSection_ ? groupEffects_ : clipEffects_;
  const QString effect = what.section(QLatin1Char(':'), 1);
  (audio ? sound->effects() : video)->add(effect.section(QLatin1Char('\n'), 0, 0), effect.section(QLatin1Char('\n'), 1));
  return true;
}

void Inspector::set(const std::string& key, const json::Value& value) {
  if (updating_ || state_.selectedLayerId.isEmpty()) return;
  state_.setLayerValue(state_.selectedLayerId.toStdString(), key, value);
}

void Inspector::refreshGroup() {
  updating_ = true;
  const json::Value* group = state_.group(state_.groupOf(state_.selectedLayerId.toStdString()));
  groupSection_->setVisible(group != nullptr);
  noGroup_->setVisible(group == nullptr);
  groupTitle_->setTitle(group ? text(group->find("name")) : QString());
  const json::Value* opacity = group ? group->find("opacity") : nullptr;
  groupOpacity_->setValue(opacity && opacity->isNumber() ? opacity->asNumber() : 1);
  updating_ = false;
  groupProperties_->refresh();
  groupEffects_->refresh();
  groupAudio_->refresh();
  groupAudio_->effects()->refresh();
}

void Inspector::refreshClip() {
  updating_ = true;
  const json::Value* clip = state_.clip(state_.selectedLayerId.toStdString(), state_.selectedClipId);
  clipPages_->setCurrentIndex(clip ? 1 : 0);
  clipSection_->setVisible(clip != nullptr);
  clipName_->setText(clip ? text(clip->find("name")) : QString());
  clipName_->setCursorPosition(0);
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
  layerSection_->setEnabled(layer != nullptr);
  layerAudio_->refresh();
  compositionAudio_->refresh();
  const auto number = [](const json::Value* owner, const char* key, double fallback) {
    const json::Value* v = owner && owner->isObject() ? owner->find(key) : nullptr;
    return v && v->isNumber() ? v->asNumber() : fallback;
  };
  const auto flag = [&](const char* key) { const json::Value* v = layer ? layer->find(key) : nullptr; return v && v->isBool() && v->asBool(); };
  const json::Value& project = state_.project();
  const QString name = project.isObject() ? text(project.find("name")) : QString();
  compositionTitle_->setTitle(tr("%1 (%2 x %3)").arg(name.isEmpty() ? tr("Untitled") : name).arg(number(&project, "width", 0)).arg(number(&project, "height", 0)));
  name_->setText(layer ? text(layer->find("name")) : QString());
  opacity_->setValue(number(layer, "opacity", 1));
  blend_->setMode(layer ? text(layer->find("blend")) : QString());
  layerProperties_->refresh();
  bypass_->setChecked(flag("bypass"));
  if (layer) opacityStrip_->setTarget(ProjectState::layerPath(state_.selectedLayerId.toStdString()), "opacity", logic::ownerParam("layer", *layer, "opacity"), QStringLiteral("layer"));
  else opacityStrip_->setTarget({}, {}, {}, {});
  animateOpacity_->setChecked(layer && state_.animation(ProjectState::layerPath(state_.selectedLayerId.toStdString()), "opacity"));
  solo_->setChecked(flag("solo"));
  updating_ = false;
}

}  // namespace prism::ui
