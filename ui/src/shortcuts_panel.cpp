#include "shortcuts_panel.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QSettings>

#include <algorithm>
#include <QHeaderView>
#include <QUuid>
#include <QVBoxLayout>

#include "logic/model.h"
#include "logic/params.h"
#include "logic/registry.h"
#include "logic/shortcuts.h"
#include "preferences.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
}  // namespace

QString keyCode(const QKeyEvent* event) {
#ifdef _WIN32
  // The Windows virtual key: the physical key whatever the modifiers.
  const quint32 vk = event->nativeVirtualKey();
  if (vk >= 'A' && vk <= 'Z') return QStringLiteral("Key") + QChar(static_cast<char>(vk));
  if (vk >= '0' && vk <= '9') return QStringLiteral("Digit") + QChar(static_cast<char>(vk));
  if (vk >= 0x60 && vk <= 0x69) return QStringLiteral("Numpad%1").arg(vk - 0x60);
  if (vk >= 0x70 && vk <= 0x7b) return QStringLiteral("F%1").arg(vk - 0x6f);
  switch (vk) {
    case 0x20: return QStringLiteral("Space");
    case 0x0d: return QStringLiteral("Enter");
    case 0x09: return QStringLiteral("Tab");
    case 0x08: return QStringLiteral("Backspace");
    case 0x2e: return QStringLiteral("Delete");
    case 0x25: return QStringLiteral("ArrowLeft");
    case 0x26: return QStringLiteral("ArrowUp");
    case 0x27: return QStringLiteral("ArrowRight");
    case 0x28: return QStringLiteral("ArrowDown");
    case 0xbd: return QStringLiteral("Minus");
    case 0xbb: return QStringLiteral("Equal");
    case 0xbc: return QStringLiteral("Comma");
    case 0xbe: return QStringLiteral("Period");
    case 0xbf: return QStringLiteral("Slash");
    case 0xba: return QStringLiteral("Semicolon");
    case 0xdb: return QStringLiteral("BracketLeft");
    case 0xdd: return QStringLiteral("BracketRight");
    default: break;
  }
#endif
  const int key = event->key();
  if (key >= Qt::Key_A && key <= Qt::Key_Z) return QStringLiteral("Key") + QChar('A' + (key - Qt::Key_A));
  if (key >= Qt::Key_0 && key <= Qt::Key_9) return QStringLiteral("Digit") + QChar('0' + (key - Qt::Key_0));
  if (key >= Qt::Key_F1 && key <= Qt::Key_F12) return QStringLiteral("F%1").arg(key - Qt::Key_F1 + 1);
  switch (key) {
    case Qt::Key_Space: return QStringLiteral("Space");
    case Qt::Key_Return: case Qt::Key_Enter: return QStringLiteral("Enter");
    case Qt::Key_Tab: return QStringLiteral("Tab");
    case Qt::Key_Left: return QStringLiteral("ArrowLeft");
    case Qt::Key_Up: return QStringLiteral("ArrowUp");
    case Qt::Key_Right: return QStringLiteral("ArrowRight");
    case Qt::Key_Down: return QStringLiteral("ArrowDown");
    default: return {};
  }
}

ShortcutsPanel::ShortcutsPanel(ProjectState& state, QWidget* parent) : QWidget(parent), state_(state) {
  setObjectName(QStringLiteral("shortcutsPanel"));
  auto* layout = new QVBoxLayout(this);
  auto* row = new QHBoxLayout();
  source_ = new QComboBox(this);
  source_->setObjectName(QStringLiteral("shortcutSource"));
  source_->addItem(tr("Key"), QStringLiteral("key"));
  source_->addItem(QStringLiteral("MIDI"), QStringLiteral("midi"));
  source_->addItem(QStringLiteral("OSC"), QStringLiteral("osc"));
  source_->addItem(QStringLiteral("DMX"), QStringLiteral("dmx"));
  row->addWidget(source_);
  target_ = new TargetBox(this);
  target_->fill = [this] { refreshTargets(); };
  target_->setObjectName(QStringLiteral("shortcutTarget"));
  target_->setMinimumContentsLength(18);
  target_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  mode_ = new QComboBox(this);
  mode_->setObjectName(QStringLiteral("shortcutMode"));
  ownMode_ = new QComboBox(this);
  ownMode_->setObjectName(QStringLiteral("shortcutOwnMode"));
  mode_->addItem(tr("Auto"), QString());
  for (const auto& [label, value] : std::vector<std::pair<QString, QString>>{{tr("Toggle"), QStringLiteral("toggle")},
                                                                            {tr("Hold"), QStringLiteral("momentary")}, {tr("Trigger"), QStringLiteral("trigger")},
                                                                            {tr("Set to max"), QStringLiteral("set")},
                                                                            {tr("Value (faders)"), QStringLiteral("value")}, {tr("Relative (encoders)"), QStringLiteral("relative")}})
    for (QComboBox* box : {mode_, ownMode_}) box->addItem(label, value);
  assign_ = new QPushButton(tr("Learn"), this);
  assign_->setObjectName(QStringLiteral("shortcutAssign"));
  assign_->setCheckable(true);
  row->addWidget(mode_, 1);
  row->addWidget(assign_);
  layout->addWidget(target_);  // long names: a line of their own
  layout->addLayout(row);
  hint_ = new QLabel(this);
  hint_->setObjectName(QStringLiteral("shortcutHint"));
  layout->addWidget(hint_);
  table_ = new QTableWidget(0, 4, this);
  table_->setObjectName(QStringLiteral("shortcutTable"));
  table_->setHorizontalHeaderLabels({tr("Key"), tr("Target"), tr("Mode"), tr("On")});
  table_->verticalHeader()->hide();
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  table_->setSelectionMode(QAbstractItemView::SingleSelection);
  table_->setFixedHeight(130);
  layout->addWidget(table_);
  // How the chosen shortcut works.
  options_ = new QWidget(this);
  options_->setObjectName(QStringLiteral("shortcutOptions"));
  auto* lines = new QVBoxLayout(options_);
  lines->setContentsMargins(0, 0, 0, 0);
  targetMode_ = new QComboBox(options_);
  targetMode_->setObjectName(QStringLiteral("shortcutTargetMode"));
  targetMode_->addItem(tr("This one"), QStringLiteral("fixed"));
  targetMode_->addItem(tr("The selected one"), QStringLiteral("selected"));
  targetMode_->setToolTip(tr("This one: always the layer, group or clip it was assigned to. The selected one: whichever is selected then."));
  const auto range = [this](const char* name, const QString& prefix, const QString& tip) {
    auto* box = new QDoubleSpinBox(options_);
    box->setObjectName(QLatin1String(name));
    box->setRange(0, 1);
    box->setDecimals(2);
    box->setSingleStep(0.05);
    box->setPrefix(prefix);
    box->setToolTip(tip);
    box->setKeyboardTracking(false);
    box->setButtonSymbols(QAbstractSpinBox::NoButtons);
    return box;
  };
  min_ = range("shortcutMin", tr("from "), tr("The value at the low end, as a part of the whole range."));
  max_ = range("shortcutMax", tr("to "), tr("The value at the high end, as a part of the whole range."));
  invert_ = new QCheckBox(tr("Invert"), options_);
  invert_->setObjectName(QStringLiteral("shortcutInvert"));
  feedback_ = new QCheckBox(tr("Feedback"), options_);
  feedback_->setObjectName(QStringLiteral("shortcutFeedback"));
  feedback_->setToolTip(tr("Sends the value back to the controller (MIDI and OSC)."));
  auto* top = new QHBoxLayout();
  top->addWidget(targetMode_, 1);
  top->addWidget(ownMode_, 1);
  auto* bottom = new QHBoxLayout();
  bottom->addWidget(min_, 1);
  bottom->addWidget(max_, 1);
  auto* switches = new QHBoxLayout();
  switches->addWidget(invert_);
  switches->addWidget(feedback_);
  switches->addStretch(1);
  lines->addLayout(top);
  lines->addLayout(bottom);
  lines->addLayout(switches);
  layout->addWidget(options_);
  connect(table_, &QTableWidget::currentCellChanged, this, [this] { showOptions(); });
  connect(targetMode_, &QComboBox::currentIndexChanged, this, [this] { change("targetMode", targetMode_->currentData().toString().toStdString()); });
  connect(ownMode_, &QComboBox::currentIndexChanged, this, [this] { change("mode", ownMode_->currentData().toString().toStdString()); });
  connect(min_, &QDoubleSpinBox::valueChanged, this, [this](double value) { change("min", value); });
  connect(max_, &QDoubleSpinBox::valueChanged, this, [this](double value) { change("max", value); });
  connect(invert_, &QCheckBox::toggled, this, [this](bool on) { change("invert", on); });
  connect(feedback_, &QCheckBox::toggled, this, [this](bool on) { change("feedback", on); });
  remove_ = new QPushButton(tr("Remove"), this);
  remove_->setObjectName(QStringLiteral("shortcutRemove"));
  layout->addWidget(remove_);
  auto* kept = new QHBoxLayout();
  presetBox_ = new QComboBox(this);
  presetBox_->setObjectName(QStringLiteral("shortcutPreset"));
  auto* save = new QPushButton(tr("Save…"), this);
  save->setObjectName(QStringLiteral("shortcutPresetSave"));
  save->setToolTip(tr("Keeps all shortcuts of this project under a name."));
  auto* drop = new QPushButton(tr("Delete"), this);
  drop->setObjectName(QStringLiteral("shortcutPresetDelete"));
  kept->addWidget(presetBox_, 1);
  kept->addWidget(save);
  kept->addWidget(drop);
  layout->addLayout(kept);
  const auto fillPresets = [this] {
    const QSignalBlocker blocker(presetBox_);
    presetBox_->clear();
    presetBox_->addItem(tr("Presets…"), QString());
    for (const QString& name : presets()) presetBox_->addItem(name, name);
  };
  fillPresets();
  askPresetName = [this] { return nativeDialogsAllowed() ? QInputDialog::getText(this, tr("Save shortcuts"), tr("Name"), QLineEdit::Normal, tr("My controller")).trimmed() : QString(); };
  connect(save, &QPushButton::clicked, this, [this, fillPresets] { if (const QString name = askPresetName(); !name.isEmpty()) { savePreset(name); fillPresets(); presetBox_->setCurrentIndex(0); } });
  connect(drop, &QPushButton::clicked, this, [this, fillPresets] {
    if (presetBox_->currentData().toString().isEmpty()) { emit message(tr("Choose a preset first.")); return; }
    deletePreset(presetBox_->currentData().toString());
    fillPresets();
  });
  connect(presetBox_, &QComboBox::currentIndexChanged, this, [this] {
    const QString name = presetBox_->currentData().toString();
    if (!name.isEmpty() && loadPreset(name)) emit message(tr("Loaded the shortcuts \"%1\".").arg(name));
  });

  connect(assign_, &QPushButton::toggled, this, [this](bool on) {
    capturing_ = on;
    dmxLast_.clear();
    const QString source = source_->currentData().toString();
    const QString what = source == QLatin1String("osc") ? tr("Send an OSC message") : source == QLatin1String("dmx") ? tr("Move a DMX channel")
                       : source == QLatin1String("midi") ? tr("Move a MIDI control or press a note") : tr("Press the key");
    if (on && source == QLatin1String("midi")) emit midiWanted();
    hint_->setText(on ? tr("%1 for %2, or click another control first (Escape cancels).").arg(what, target_->currentText()) : QString());
  });
  connect(remove_, &QPushButton::clicked, this, [this] {
    const int row = table_->currentRow();
    const json::Value* list = state_.project().find("shortcuts");
    if (row < 0 || !list || !list->isArray() || row >= static_cast<int>(list->asArray().size())) return;
    json::Array next = list->asArray();
    next.erase(next.begin() + row);
    state_.setShortcuts(next);
    refresh();
  });
  connect(table_, &QTableWidget::cellChanged, this, [this](int row, int column) {
    const json::Value* list = state_.project().find("shortcuts");
    if (column != 3 || !list || !list->isArray() || row >= static_cast<int>(list->asArray().size())) return;
    json::Array next = list->asArray();
    json::Object item = next[static_cast<std::size_t>(row)].asObject();
    const bool on = table_->item(row, 3)->checkState() == Qt::Checked;
    const json::Value* enabled = item.count("enabled") ? &item["enabled"] : nullptr;
    if (enabled && enabled->isBool() && enabled->asBool() == on) return;
    item["enabled"] = on;
    next[static_cast<std::size_t>(row)] = item;
    state_.setShortcuts(next);
  });
  refreshTargets();
  refresh();
}

void ShortcutsPanel::refreshTargets() {
  const QString keep = target_->currentData().toString();
  target_->clear();
  // Held in locals: a range-for over a temporary's member would dangle.
  const json::Value compositionParams = logic::propertyParamList("composition"), layerParams = logic::propertyParamList("layer");
  for (const json::Value& param : compositionParams.asArray())
    target_->addItem(tr("Composition › %1").arg(text(param.find("label"))), QStringLiteral("composition/") + text(param.find("key")));
  const std::string layerId = state_.selectedLayerId.toStdString();
  if (const json::Value* layer = state_.layer(layerId)) {
    for (const json::Value& param : layerParams.asArray())
      target_->addItem(tr("%1 › %2").arg(text(layer->find("name")), text(param.find("label"))),
                       QStringLiteral("layer/%1/%2").arg(state_.selectedLayerId, text(param.find("key"))));
    for (const auto& [label, action] : {std::pair{tr("Clear"), "clear"}, {tr("Previous clip"), "previous"}, {tr("Next clip"), "next"}})
      target_->addItem(tr("%1 › %2").arg(text(layer->find("name")), label), QStringLiteral("action/layer/%1/%2").arg(state_.selectedLayerId, QLatin1String(action)));
  }
  // The group, the clip, and every effect of what is selected.
  const auto params = [&](const char* scope, const std::string& id, const json::Value* owner) {
    if (!owner) return;
    const json::Value list = logic::propertyParamList(scope);
    for (const json::Value& param : list.asArray())
      target_->addItem(tr("%1 › %2").arg(text(owner->find("name")), text(param.find("label"))), QStringLiteral("%1/%2/%3").arg(QLatin1String(scope), QString::fromStdString(id), text(param.find("key"))));
  };
  const auto effects = [&](const json::Value* owner) {
    if (!owner) return;
    for (const bool audio : {false, true}) {
      const json::Value* list = owner->find(audio ? "audioEffects" : "effects");
      if (!list || !list->isArray()) continue;
      for (const json::Value& effect : list->asArray()) {
        const json::Value* definition = logic::Registry::instance().definition(audio ? logic::Registry::Kind::AudioEffect : logic::Registry::Kind::Effect, text(effect.find("type")).toStdString());
        if (!definition) continue;
        const QString path = QStringLiteral("%1/%2/").arg(audio ? QStringLiteral("audiofx") : QStringLiteral("effect"), text(effect.find("id"))), name = text(definition->find("name"));
        target_->addItem(tr("%1 › On").arg(name), path + QStringLiteral("enabled"));
        if (!audio) target_->addItem(tr("%1 › Opacity").arg(name), path + QStringLiteral("opacity"));
        const json::Value* list2 = definition->find("params");
        if (list2 && list2->isArray())
          for (const json::Value& param : list2->asArray()) {
            const QString type = text(param.find("type")), key = text(param.find("key"));
            if (type == QLatin1String("color") || type == QLatin1String("point") || type == QLatin1String("text")) continue;
            target_->addItem(tr("%1 › %2").arg(name, text(param.find("label")).isEmpty() ? key : text(param.find("label"))), path + key);
          }
      }
    }
  };
  effects(state_.layer(layerId));
  const std::string groupId = state_.groupOf(layerId);
  if (const json::Value* group = state_.group(groupId)) {
    params("group", groupId, group);
    target_->addItem(tr("%1 › Clear").arg(text(group->find("name"))), QStringLiteral("action/group/%1/clear").arg(QString::fromStdString(groupId)));
    effects(group);
  }
  if (const json::Value* clip = state_.clip(layerId, state_.selectedClipId)) {
    target_->addItem(tr("%1 › Trigger").arg(text(clip->find("name"))), QStringLiteral("action/clip/%1/trigger").arg(QString::fromStdString(state_.selectedClipId)));
    params("clip", state_.selectedClipId, clip);
    effects(clip);
  }
  effects(&state_.project());
  for (const auto& [id, name] : state_.decks()) target_->addItem(tr("Deck %1").arg(QString::fromStdString(name)), QStringLiteral("action/deck/%1").arg(QString::fromStdString(id)));
  for (int column = 0; column < state_.columns(); ++column) target_->addItem(tr("Trigger column %1").arg(column + 1), QStringLiteral("action/column/%1").arg(column));
  for (const auto& [label, action] : {std::pair{tr("Clear all layers"), "clear"}, {tr("Previous column"), "previous-column"}, {tr("Next column"), "next-column"}, {tr("Tap tempo"), "tap"},
                                      {tr("Resync"), "resync"}, {tr("Crossfader A"), "fade-a"}, {tr("Crossfader B"), "fade-b"}})
    target_->addItem(label, QStringLiteral("action/composition/") + QLatin1String(action));
  const int index = target_->findData(keep);
  if (index >= 0) target_->setCurrentIndex(index);
  else if (!keep.isEmpty() && capturing_) setTarget(keep);  // clicked, and not in the list
}

void ShortcutsPanel::setTarget(const QString& path) {
  int index = target_->findData(path);
  if (index < 0) {
    json::Value project = state_.project();
    QString label = QString::fromStdString(logic::describePath(project, path.toStdString()));
    if (path.startsWith(QLatin1String("action/clip/")))
      for (const json::Value* layer : state_.layersTopDown())
        if (const json::Value* clip = state_.clip(text(layer->find("id")).toStdString(), path.section(QLatin1Char('/'), 2, 2).toStdString())) label = tr("%1 › Trigger").arg(text(clip->find("name")));
    target_->addItem(label, path);
    index = target_->count() - 1;
  }
  target_->setCurrentIndex(index);
  if (capturing_) hint_->setText(tr("Now give the input for %1 (Escape cancels).").arg(target_->currentText()));
}

namespace {
constexpr const char* kPresets = "shortcuts/presets";  // { name: [shortcut…] } as JSON
json::Object readPresets() {
  try {
    const json::Value all = json::parse(QSettings().value(QLatin1String(kPresets)).toString().toStdString());
    if (all.isObject()) return all.asObject();
  } catch (const std::exception&) {}
  return {};
}
void writePresets(const json::Object& all) { QSettings().setValue(QLatin1String(kPresets), QString::fromStdString(json::serialize(json::Value(all)))); }
}  // namespace

QStringList ShortcutsPanel::presets() const {
  QStringList out;
  for (const auto& [name, list] : readPresets()) if (list.isArray()) out << QString::fromStdString(name);
  return out;
}

void ShortcutsPanel::savePreset(const QString& name) {
  const json::Value* list = state_.project().find("shortcuts");
  json::Object all = readPresets();
  all[name.left(80).toStdString()] = list && list->isArray() ? *list : json::Value(json::Array{});
  writePresets(all);
}

bool ShortcutsPanel::loadPreset(const QString& name) {
  const json::Object all = readPresets();
  const auto found = all.find(name.toStdString());
  if (found == all.end() || !found->second.isArray()) return false;
  state_.setShortcuts(found->second.asArray());
  refresh();
  return true;
}

void ShortcutsPanel::deletePreset(const QString& name) {
  json::Object all = readPresets();
  all.erase(name.toStdString());
  writePresets(all);
}

void ShortcutsPanel::change(const char* field, const json::Value& value) {
  const json::Value* list = state_.project().find("shortcuts");
  const int row = table_->currentRow();
  if (updating_ || row < 0 || !list || !list->isArray() || row >= static_cast<int>(list->asArray().size())) return;
  json::Array next = list->asArray();
  json::Object item = next[static_cast<std::size_t>(row)].asObject();
  item[field] = value;
  next[static_cast<std::size_t>(row)] = item;
  state_.setShortcuts(next);
  refresh();
}

void ShortcutsPanel::showOptions() {
  const json::Value* list = state_.project().find("shortcuts");
  const int row = table_->currentRow();
  const bool shown = row >= 0 && list && list->isArray() && row < static_cast<int>(list->asArray().size());
  options_->setVisible(shown);
  remove_->setEnabled(shown);
  if (!shown) return;
  const json::Value& item = list->asArray()[static_cast<std::size_t>(row)];
  const auto number = [&](const char* key, double fallback) { const json::Value* v = item.find(key); return v && v->isNumber() ? v->asNumber() : fallback; };
  const auto on = [&](const char* key) { const json::Value* v = item.find(key); return v && v->isBool() && v->asBool(); };
  updating_ = true;
  const QString target = text(item.find("target")), source = text(item.find("source"));
  bool movable = false;  // only what is selected can stand in for it
  for (const char* scope : {"layer/", "clip/", "group/", "action/clip/", "action/layer/", "action/group/"}) movable = movable || target.startsWith(QLatin1String(scope));
  targetMode_->setVisible(movable);
  targetMode_->setCurrentIndex(text(item.find("targetMode")) == QLatin1String("selected") ? 1 : 0);
  ownMode_->setCurrentIndex(std::max(0, ownMode_->findData(text(item.find("mode")))));
  min_->setValue(number("min", 0));
  max_->setValue(number("max", 1));
  invert_->setChecked(on("invert"));
  feedback_->setVisible(source == QLatin1String("midi") || source == QLatin1String("osc"));
  feedback_->setChecked(on("feedback"));
  updating_ = false;
}

void ShortcutsPanel::refresh() {
  const QSignalBlocker blocker(table_);
  const json::Value* list = state_.project().find("shortcuts");
  const json::Array none;
  const json::Array& shortcuts = list && list->isArray() ? list->asArray() : none;
  table_->setRowCount(static_cast<int>(shortcuts.size()));
  json::Value project = state_.project();  // describePath resolves on a copy
  for (int row = 0; row < static_cast<int>(shortcuts.size()); ++row) {
    const json::Value& item = shortcuts[static_cast<std::size_t>(row)];
    const QString source = text(item.find("source"));
    const json::Value* in = item.find("input");
    QString key = source;
    if (source == QLatin1String("key") && in) key = QString::fromStdString(logic::describeKey(*in));
    else if (source == QLatin1String("midi") && in) key = QString::fromStdString(logic::describeMidi(*in));
    else if (source == QLatin1String("osc") && in) key = text(in->find("address"));
    else if (source == QLatin1String("dmx") && in && in->find("universe") && in->find("dmxChannel"))
      key = tr("Universe %1 · ch %2").arg(in->find("universe")->asNumber()).arg(in->find("dmxChannel")->asNumber());
    const QString target = QString::fromStdString(logic::describePath(project, text(item.find("target")).toStdString()));
    const QStringList cells{key, target, text(item.find("mode"))};
    for (int column = 0; column < 3; ++column) table_->setItem(row, column, new QTableWidgetItem(cells[column]));
    auto* on = new QTableWidgetItem();
    on->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
    const json::Value* enabled = item.find("enabled");
    on->setCheckState(!enabled || !enabled->isBool() || enabled->asBool() ? Qt::Checked : Qt::Unchecked);
    table_->setItem(row, 3, on);
  }
  showOptions();
}

bool ShortcutsPanel::captureOsc(const QString& address) {
  if (learning() != QLatin1String("osc")) return false;
  add(json::Object{{"address", address.left(256).toStdString()}});
  return true;
}

bool ShortcutsPanel::captureMidi(const std::vector<std::uint8_t>& bytes) {
  if (learning() != QLatin1String("midi")) return false;
  const auto input = logic::parseMidi(bytes);
  // A note off (or note on at velocity 0) waits for the next press.
  if (input && (input->pressed || input->type != "note"))
    add(json::Object{{"type", input->type}, {"channel", input->channel}, {"number", input->number}, {"device", ""}});
  return true;
}

bool ShortcutsPanel::captureDmx(int universe, const std::vector<std::uint8_t>& channels) {
  if (learning() != QLatin1String("dmx")) return false;
  const auto previous = dmxLast_.find(universe);
  if (previous != dmxLast_.end())
    for (std::size_t channel = 0; channel < channels.size(); ++channel) {
      const int before = channel < previous->second.size() ? previous->second[channel] : 0;
      if (std::abs(static_cast<int>(channels[channel]) - before) > 8) {
        add(json::Object{{"universe", universe}, {"dmxChannel", static_cast<double>(channel + 1)}});
        return true;
      }
    }
  dmxLast_[universe] = channels;
  return true;
}

bool ShortcutsPanel::capture(const QString& code, bool shift, bool ctrl, bool alt) {
  if (!capturing_) return false;
  if (source_->currentData().toString() != QLatin1String("key")) {
    if (code == QLatin1String("Escape")) assign_->setChecked(false);
    return code == QLatin1String("Escape");
  }
  if (code == QLatin1String("Escape")) {
    assign_->setChecked(false);
    return true;
  }
  if (code.isEmpty()) return true;  // modifiers alone, or a key without a code
  add(json::Object{{"code", code.toStdString()}, {"shift", shift}, {"ctrl", ctrl}, {"alt", alt}});
  return true;
}

// One input drives one target per source: assigning it again moves it.
void ShortcutsPanel::add(const json::Value& input) {
  const QString source = source_->currentData().toString();
  const std::string target = target_->currentData().toString().toStdString();
  json::Value project = state_.project();
  const QString chosen = mode_->currentData().toString();
  const std::string mode = chosen.isEmpty() ? logic::defaultShortcutMode(project, target) : chosen.toStdString();
  const json::Value* list = state_.project().find("shortcuts");
  json::Array next = list && list->isArray() ? list->asArray() : json::Array{};
  auto sameInput = [&](const json::Value& other) {
    if (source == QLatin1String("key")) return logic::describeKey(other) == logic::describeKey(input);
    if (source == QLatin1String("osc")) return text(other.find("address")) == text(input.find("address"));
    if (source == QLatin1String("midi")) {
      // [type, channel, number (0 for pitch), device], as ShortcutManager keys them.
      const auto key = [](const json::Value& in) {
        const std::string type = text(in.find("type")).toStdString();
        const json::Value* number = in.find("number");
        return type + "|" + json::serialize(in.find("channel") ? *in.find("channel") : json::Value()) + "|" + (type == "pitch" ? std::string("0") : json::serialize(number ? *number : json::Value())) + "|" + text(in.find("device")).toStdString();
      };
      return key(other) == key(input);
    }
    return json::serialize(other.find("universe") ? *other.find("universe") : json::Value()) == json::serialize(*input.find("universe")) &&
           json::serialize(other.find("dmxChannel") ? *other.find("dmxChannel") : json::Value()) == json::serialize(*input.find("dmxChannel"));
  };
  next.erase(std::remove_if(next.begin(), next.end(), [&](const json::Value& item) {
    const json::Value* other = item.find("input");
    return text(item.find("source")) == source && other && sameInput(*other);
  }), next.end());
  next.push_back(json::Object{{"id", "shortcut-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString()}, {"source", source.toStdString()}, {"target", target},
                              {"targetMode", "fixed"}, {"mode", mode}, {"input", input}, {"min", 0}, {"max", 1}, {"invert", false}, {"feedback", true},
                              {"value", 1}, {"group", ""}, {"enabled", true}});
  state_.setShortcuts(next);
  assign_->setChecked(false);
  refresh();
  emit message(tr("%1 → %2").arg(table_->item(table_->rowCount() - 1, 0)->text(), target_->currentText()));
}

}  // namespace prism::ui
