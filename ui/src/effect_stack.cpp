#include "effect_stack.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QSlider>
#include <QVBoxLayout>

#include <cmath>

#include "animation_editor.h"
#include "animation_strip.h"
#include "effect_browser.h"
#include "param_control.h"

#include <QToolButton>
#include "logic/registry.h"
#include "preferences.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double number(const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }
constexpr int kIdRole = Qt::UserRole + 1;
const json::Value* definitionOf(const json::Value& effect, bool audio) {
  return logic::Registry::instance().definition(audio ? logic::Registry::Kind::AudioEffect : logic::Registry::Kind::Effect, text(effect.find("type")).toStdString());
}
}  // namespace

EffectStack::EffectStack(ProjectState& state, QWidget* parent, bool audio) : QWidget(parent), state_(state), audio_(audio) {
  setObjectName(QStringLiteral("effectStack"));
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  auto* title = new QLabel(audio ? tr("Audio effects") : tr("Effects"), this);
  QFont font = title->font();
  font.setBold(true);
  title->setFont(font);
  layout->addWidget(title);
  list_ = new QListWidget(this);
  list_->setObjectName(QStringLiteral("effectList"));
  list_->setMaximumHeight(140);
  layout->addWidget(list_);
  auto* buttons = new QHBoxLayout();
  add_ = new QPushButton(tr("Add…"), this);
  add_->setObjectName(QStringLiteral("effectAdd"));
  remove_ = new QPushButton(tr("Remove"), this);
  remove_->setObjectName(QStringLiteral("effectRemove"));
  up_ = new QPushButton(tr("Up"), this);
  up_->setObjectName(QStringLiteral("effectUp"));
  down_ = new QPushButton(tr("Down"), this);
  down_->setObjectName(QStringLiteral("effectDown"));
  for (QPushButton* button : {add_, remove_, up_, down_}) buttons->addWidget(button);
  layout->addLayout(buttons);
  params_ = new QWidget(this);
  params_->setObjectName(QStringLiteral("effectParams"));
  form_ = new QFormLayout(params_);
  form_->setContentsMargins(0, 4, 0, 0);
  layout->addWidget(params_);

  chooseEffect = [this] {
    EffectBrowser browser(this, audio_ ? logic::Registry::Kind::AudioEffect : logic::Registry::Kind::Effect);
    return browser.exec() == QDialog::Accepted ? browser.chosen() : QString();
  };
  owner = [this] { return state_.selectedLayerId.isEmpty() ? std::nullopt : std::optional(ProjectState::layerPath(state_.selectedLayerId.toStdString())); };
  // Edits only happen with an owner: without one the stack is disabled.
  const auto ownerPath = [this] { return owner().value_or(std::string()); };
  connect(add_, &QPushButton::clicked, this, [this, ownerPath] {
    const QString type = chooseEffect ? chooseEffect() : QString();
    if (type.isEmpty()) return;
    QString error;
    const std::string id = owner() ? state_.addEffect(ownerPath(), type.toStdString(), &error, audio_) : std::string();
    if (id.empty()) { emit problem(error); return; }
    refresh();
    selectEffect(id);
  });
  connect(remove_, &QPushButton::clicked, this, [this, ownerPath] {
    const std::string id = selectedEffect();
    if (id.empty()) return;
    const int row = list_->currentRow();
    state_.removeEffect(ownerPath(), id, audio_);
    refresh();
    if (list_->count()) list_->setCurrentRow(std::min(row, list_->count() - 1));
  });
  auto move = [this, ownerPath](int delta) {
    const std::string id = selectedEffect();
    const int row = list_->currentRow();
    if (id.empty() || row + delta < 0 || row + delta >= list_->count()) return;
    state_.moveEffect(ownerPath(), id, row + delta, audio_);
    refresh();
    selectEffect(id);
  };
  connect(up_, &QPushButton::clicked, this, [move] { move(-1); });
  connect(down_, &QPushButton::clicked, this, [move] { move(1); });
  connect(list_, &QListWidget::currentRowChanged, this, [this] {
    if (!updating_) rebuildParams();
  });
  connect(list_, &QListWidget::itemChanged, this, [this, ownerPath](QListWidgetItem* item) {
    if (updating_) return;
    state_.setEffectValue(ownerPath(), item->data(kIdRole).toString().toStdString(), "enabled", item->checkState() == Qt::Checked, audio_);
  });
  refresh();
}

std::string EffectStack::selectedEffect() const {
  const QListWidgetItem* item = list_->currentItem();
  return item ? item->data(kIdRole).toString().toStdString() : std::string();
}

void EffectStack::selectEffect(const std::string& effectId) {
  for (int row = 0; row < list_->count(); ++row)
    if (list_->item(row)->data(kIdRole).toString().toStdString() == effectId) list_->setCurrentRow(row);
}

void EffectStack::refresh() {
  updating_ = true;
  const std::string keep = selectedEffect();
  list_->clear();
  const std::optional<std::string> path = owner();
  const json::Value* layer = path ? state_.ownerValue(*path) : nullptr;
  const json::Value* effects = layer ? layer->find(audio_ ? "audioEffects" : "effects") : nullptr;
  if (effects && effects->isArray()) {
    for (const json::Value& effect : effects->asArray()) {
      const json::Value* definition = definitionOf(effect, audio_);
      auto* item = new QListWidgetItem(definition ? text(definition->find("name")) : text(effect.find("type")), list_);
      item->setData(kIdRole, text(effect.find("id")));
      item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
      const json::Value* enabled = effect.find("enabled");
      item->setCheckState(!enabled || !enabled->isBool() || enabled->asBool() ? Qt::Checked : Qt::Unchecked);
    }
  }
  setEnabled(layer != nullptr);
  updating_ = false;
  if (!keep.empty()) selectEffect(keep);
  if (list_->currentRow() < 0 && list_->count()) list_->setCurrentRow(0);
  const bool selected = list_->currentRow() >= 0;
  remove_->setEnabled(selected);
  up_->setEnabled(selected && list_->currentRow() > 0);
  down_->setEnabled(selected && list_->currentRow() + 1 < list_->count());
  rebuildParams();
}

void EffectStack::rebuildParams() {
  while (form_->rowCount()) form_->removeRow(0);
  const std::optional<std::string> current = owner();
  const std::string ownerPath = current.value_or(std::string()), effectId = selectedEffect();
  const bool selected = list_->currentRow() >= 0;
  remove_->setEnabled(selected);
  up_->setEnabled(selected && list_->currentRow() > 0);
  down_->setEnabled(selected && list_->currentRow() + 1 < list_->count());
  const json::Value* effect = current ? state_.effect(ownerPath, effectId, audio_) : nullptr;
  if (!effect) return;
  const json::Value* definition = definitionOf(*effect, audio_);
  const json::Value* values = effect->find("params");
  auto setParam = [this, ownerPath, effectId](const std::string& key, const json::Value& value) { state_.setEffectParam(ownerPath, effectId, key, value, audio_); };

  // Opacity and blend of the effect itself (audio effects have Dry/Wet).
  if (!audio_) {
  auto* opacity = new QSlider(Qt::Horizontal, params_);
  opacity->setObjectName(QStringLiteral("effectOpacity"));
  opacity->setRange(0, 1000);
  opacity->setValue(static_cast<int>(std::lround(number(effect->find("opacity"), 1) * 1000)));
  connect(opacity, &QSlider::valueChanged, this, [this, ownerPath, effectId](int value) { state_.setEffectValue(ownerPath, effectId, "opacity", value / 1000.0); });
  form_->addRow(tr("Opacity"), opacity);
  auto* blend = new QComboBox(params_);
  blend->setObjectName(QStringLiteral("effectBlend"));
  for (const std::string& id : logic::Registry::instance().blendIds()) blend->addItem(QString::fromStdString(id), QString::fromStdString(id));
  blend->setCurrentIndex(std::max(0, blend->findData(text(effect->find("blend")))));
  connect(blend, &QComboBox::currentIndexChanged, this, [this, ownerPath, effectId, blend](int) {
    state_.setEffectValue(ownerPath, effectId, "blend", blend->currentData().toString().toStdString());
  });
  form_->addRow(tr("Blend"), blend);
  }

  const json::Value* params = definition ? definition->find("params") : nullptr;
  if (!params || !params->isArray()) return;
  for (const json::Value& param : params->asArray()) {
    const std::string key = text(param.find("key")).toStdString();
    const QString label = text(param.find("label")).isEmpty() ? QString::fromStdString(key) : text(param.find("label"));
    const std::string type = text(param.find("type")).toStdString();
    const json::Value* current = values ? values->find(key) : nullptr;
    const json::Value* fallback = param.find("default");
    const json::Value& value = current ? *current : fallback ? *fallback : json::Value();
    const ParamControl control = makeParamControl(param, value, params_, [setParam, key](const json::Value& v) { setParam(key, v); });
    if (!control.widget) continue;
    // Numbers, switches and choices can be animated: a "~" button, and the strip while they are.
    if (type == "float" || type == "int" || type == "bool" || type == "choice")
      form_->addRow(label, new AnimatedRow(state_, control.widget, ProjectState::under(ownerPath, audio_ ? "audioEffects/" : "effects/") + effectId, param, AnimationEditor::panelFor(ownerPath), params_));
    else form_->addRow(label, control.widget);
  }
}

}  // namespace prism::ui
