#include "effect_stack.h"

#include <QComboBox>
#include <QDrag>
#include <QDropEvent>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QSlider>
#include <QVBoxLayout>

#include <cmath>

#include "animation_editor.h"
#include "animation_strip.h"
#include "effect_browser.h"
#include "effect_presets.h"
#include "param_control.h"

#include <QToolButton>
#include "logic/registry.h"
#include "preferences.h"
#include "rows.h"
#include "theme.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double number(const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }
constexpr int kIdRole = Qt::UserRole + 1;
const json::Value* definitionOf(const json::Value& effect, bool audio) {
  return logic::Registry::instance().definition(audio ? logic::Registry::Kind::AudioEffect : logic::Registry::Kind::Effect, text(effect.find("type")).toStdString());
}
}  // namespace

EffectList::EffectList(QWidget* parent) : QListWidget(parent) {
  setDragEnabled(true);
  setAcceptDrops(true);
}

void EffectList::startDrag(Qt::DropActions) {
  const QListWidgetItem* item = currentItem();
  if (!item || count() < 2) return;
  auto* drag = new QDrag(this);
  auto* dragged = new QMimeData;
  dragged->setData(QLatin1String(kMoveMime), item->data(kIdRole).toString().toUtf8());
  drag->setMimeData(dragged);
  drag->setPixmap(viewport()->grab(visualItemRect(item)));
  drag->exec(Qt::MoveAction);
  gap_ = -1;
  viewport()->update();
}

int EffectList::rowOf(const QMimeData* mime) const {
  const QString id = QString::fromUtf8(mime->data(QLatin1String(kMoveMime)));
  for (int row = 0; !id.isEmpty() && row < count(); ++row) if (item(row)->data(kIdRole).toString() == id) return row;
  return -1;
}

int EffectList::gapAt(const QPoint& at) const {
  for (int row = 0; row < count(); ++row) if (at.y() < visualItemRect(item(row)).center().y()) return row;
  return count();
}

// Anything else dragged here goes on to the panel, which takes effects.
void EffectList::dragEnterEvent(QDragEnterEvent* event) { if (rowOf(event->mimeData()) >= 0) event->acceptProposedAction(); else event->ignore(); }

void EffectList::dragMoveEvent(QDragMoveEvent* event) {
  if (rowOf(event->mimeData()) < 0) { event->ignore(); return; }
  gap_ = gapAt(event->position().toPoint());
  event->acceptProposedAction();
  viewport()->update();
}

void EffectList::dragLeaveEvent(QDragLeaveEvent*) { gap_ = -1; viewport()->update(); }

void EffectList::dropEvent(QDropEvent* event) {
  const int from = rowOf(event->mimeData()), gap = gapAt(event->position().toPoint());
  gap_ = -1;
  viewport()->update();
  if (from < 0) { event->ignore(); return; }
  event->acceptProposedAction();
  const int to = gap > from ? gap - 1 : gap;
  if (to != from) emit moved(item(from)->data(kIdRole).toString(), to);
}

void EffectList::paintEvent(QPaintEvent* event) {
  QListWidget::paintEvent(event);
  if (gap_ < 0 || !count()) return;
  const int y = gap_ < count() ? visualItemRect(item(gap_)).top() : visualItemRect(item(count() - 1)).bottom() - 1;
  QPainter painter(viewport());
  painter.fillRect(QRect(0, y, viewport()->width(), 2), theme::kAccent);
}

EffectStack::EffectStack(ProjectState& state, QWidget* parent, bool audio) : QWidget(parent), state_(state), audio_(audio) {
  setObjectName(QStringLiteral("effectStack"));
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  head_ = new SectionHead(audio ? tr("Audio effects") : tr("Effects"), audio ? SectionHead::Tone::Audio : SectionHead::Tone::Video, this);
  layout->addWidget(head_);
  auto* body = new QWidget(this);
  auto* bodyLayout = new QVBoxLayout(body);
  bodyLayout->setContentsMargins(0, 0, 0, 0);
  bodyLayout->setSpacing(0);
  layout->addWidget(body);
  list_ = new EffectList(body);
  list_->setObjectName(QStringLiteral("effectList"));
  list_->setFrameShape(QFrame::NoFrame);
  list_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  bodyLayout->addWidget(list_);
  const auto button = [this](const QString& label, const QString& tip, const char* name) {
    auto* out = new QPushButton(label, head_);
    out->setObjectName(QLatin1String(name));
    out->setToolTip(tip);
    out->setFlat(true);
    out->setAutoDefault(false);
    out->setFixedSize(20, 18);
    out->setFocusPolicy(Qt::NoFocus);
    head_->addControl(out);
    return out;
  };
  presetButton_ = button(QStringLiteral("P."), tr("Presets of the selected effect"), "effectPresets");
  presets_ = new QMenu(this);
  connect(presets_, &QMenu::aboutToShow, this, &EffectStack::fillPresets);
  connect(presetButton_, &QPushButton::clicked, this, [this] { presets_->popup(presetButton_->mapToGlobal(QPoint(0, presetButton_->height()))); });
  askPresetName = [this](const QString& suggestion) {
    if (!nativeDialogsAllowed()) return QString();
    return QInputDialog::getText(this, tr("Save preset"), tr("Name"), QLineEdit::Normal, suggestion);
  };
  up_ = button(QStringLiteral("↑"), tr("Moves the selected effect up"), "effectUp");
  down_ = button(QStringLiteral("↓"), tr("Moves the selected effect down"), "effectDown");
  remove_ = button(QString(), tr("Removes the selected effect"), "effectRemove");
  remove_->setIcon(theme::icon(theme::Icon::Cross));
  add_ = button(QStringLiteral("+"), audio ? tr("Adds an audio effect") : tr("Adds an effect"), "effectAdd");
  params_ = new Rows(body);
  params_->setObjectName(QStringLiteral("effectParams"));
  form_ = params_;
  bodyLayout->addWidget(params_);
  head_->control(body, QString(), true);

  chooseEffect = [this] {
    EffectBrowser browser(this, audio_ ? logic::Registry::Kind::AudioEffect : logic::Registry::Kind::Effect);
    return browser.exec() == QDialog::Accepted ? browser.chosen() : QString();
  };
  owner = [this] { return state_.selectedLayerId.isEmpty() ? std::nullopt : std::optional(ProjectState::layerPath(state_.selectedLayerId.toStdString())); };
  // Edits only happen with an owner: without one the stack is disabled.
  const auto ownerPath = [this] { return owner().value_or(std::string()); };
  connect(add_, &QPushButton::clicked, this, [this] {
    const QString type = chooseEffect ? chooseEffect() : QString();
    if (!type.isEmpty()) add(type);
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
  connect(list_, &EffectList::moved, this, [this, ownerPath](const QString& id, int row) {
    state_.moveEffect(ownerPath(), id.toStdString(), row, audio_);
    refresh();
    selectEffect(id.toStdString());
  });
  connect(list_, &QListWidget::currentRowChanged, this, [this] {
    if (!updating_) rebuildParams();
  });
  connect(list_, &QListWidget::itemChanged, this, [this, ownerPath](QListWidgetItem* item) {
    if (updating_) return;
    state_.setEffectValue(ownerPath(), item->data(kIdRole).toString().toStdString(), "enabled", item->checkState() == Qt::Checked, audio_);
  });
  refresh();
}

QWidget* EffectStack::params() const { return params_; }

void EffectStack::fillPresets() {
  presets_->clear();
  const auto path = owner();
  const json::Value* effect = path ? state_.effect(*path, selectedEffect(), audio_) : nullptr;
  if (!effect) return;
  const QString type = text(effect->find("type"));
  const QStringList names = EffectPresets::instance().names(type, audio_);
  for (const QString& name : names) presets_->addAction(name, this, [this, name] { applyPreset(name); });
  if (!names.isEmpty()) presets_->addSeparator();
  presets_->addAction(tr("Save as…"), this, [this] {
    const auto now = owner();
    const json::Value* chosen = now ? state_.effect(*now, selectedEffect(), audio_) : nullptr;
    const json::Value* definition = chosen ? definitionOf(*chosen, audio_) : nullptr;
    if (!chosen) return;
    const json::Value copy = *chosen;  // the project can change while the name is asked for
    const QString name = askPresetName(definition ? text(definition->find("name")) : QString());
    if (!name.trimmed().isEmpty()) EffectPresets::instance().save(copy, audio_, name);
  })->setObjectName(QStringLiteral("presetSave"));
  if (names.isEmpty()) return;
  QMenu* remove = presets_->addMenu(tr("Delete"));
  for (const QString& name : names) remove->addAction(name, this, [this, type, name] { EffectPresets::instance().remove(type, audio_, name); });
}

void EffectStack::applyPreset(const QString& name) {
  const auto path = owner();
  const std::string id = selectedEffect();
  const json::Value* effect = path ? state_.effect(*path, id, audio_) : nullptr;
  const json::Value preset = effect ? EffectPresets::instance().find(text(effect->find("type")), audio_, name) : json::Value();
  if (!preset.isObject()) return;
  if (const json::Value* params = preset.find("params"); params && params->isObject())
    for (const auto& [key, value] : params->asObject()) state_.setEffectParam(*path, id, key, value, audio_);
  if (!audio_)
    for (const char* key : {"opacity", "blend"}) if (const json::Value* value = preset.find(key); value && !value->isNull()) state_.setEffectValue(*path, id, key, *value, audio_);
  rebuildParams();
}

bool EffectStack::add(const QString& type, const QString& preset) {
  QString error;
  const auto path = owner();
  const std::string id = path ? state_.addEffect(*path, type.toStdString(), &error, audio_) : std::string();
  if (id.empty()) { emit problem(error); return false; }
  refresh();
  selectEffect(id);
  if (!preset.isEmpty()) applyPreset(preset);
  return true;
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
  // As high as its effects.
  list_->setFixedHeight(std::max(0, list_->count() ? list_->sizeHintForRow(0) * list_->count() : 0));
  list_->setVisible(list_->count() > 0);
  // Nothing to show: the panel says where to drop one.
  setVisible(list_->count() > 0);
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
  form_->clear();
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
  auto* opacity = new NumberField(0, 1, 3, params_);
  opacity->slider()->setObjectName(QStringLiteral("effectOpacity"));
  opacity->setPercent(true);
  opacity->setValue(number(effect->find("opacity"), 1));
  connect(opacity, &NumberField::changed, this, [this, ownerPath, effectId](double value) { state_.setEffectValue(ownerPath, effectId, "opacity", value); });
  form_->addRow(tr("Opacity"), opacity);
  auto* blend = new QComboBox(params_);
  blend->setObjectName(QStringLiteral("effectBlend"));
  for (const std::string& id : logic::Registry::instance().blendIds()) blend->addItem(BlendBox::label(QString::fromStdString(id)), QString::fromStdString(id));
  blend->setCurrentIndex(std::max(0, blend->findData(text(effect->find("blend")))));
  connect(blend, &QComboBox::currentIndexChanged, this, [this, ownerPath, effectId, blend](int) {
    state_.setEffectValue(ownerPath, effectId, "blend", blend->currentData().toString().toStdString());
  });
  form_->addRow(tr("Blend Mode"), blend);
  }

  const json::Value* params = definition ? definition->find("params") : nullptr;
  if (!params || !params->isArray()) return;
  for (const json::Value& param : params->asArray()) {
    const std::string key = text(param.find("key")).toStdString();
    const QString label = text(param.find("label")).isEmpty() ? QString::fromStdString(key) : text(param.find("label"));
    const std::string type = text(param.find("type")).toStdString();
    const json::Value* stored = values ? values->find(key) : nullptr;
    const json::Value* fallback = param.find("default");
    const json::Value& value = stored ? *stored : fallback ? *fallback : json::Value();
    const ParamControl control = makeParamControl(param, value, params_, [setParam, key](const json::Value& v) { setParam(key, v); });
    if (!control.widget) continue;
    // Numbers, switches and choices can be animated: a "~" button, and the strip while they are.
    if (type == "float" || type == "int" || type == "bool" || type == "choice")
      form_->addRow(label, new AnimatedRow(state_, control.widget, ProjectState::under(ownerPath, audio_ ? "audioEffects/" : "effects/") + effectId, param, AnimationEditor::panelFor(ownerPath), params_));
    else form_->addRow(label, control.widget);
  }
}

}  // namespace prism::ui
