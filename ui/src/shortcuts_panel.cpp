#include "shortcuts_panel.h"

#include <QHBoxLayout>

#include <algorithm>
#include <QHeaderView>
#include <QUuid>
#include <QVBoxLayout>

#include "logic/model.h"
#include "logic/params.h"
#include "logic/shortcuts.h"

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
  target_ = new QComboBox(this);
  target_->setObjectName(QStringLiteral("shortcutTarget"));
  target_->setMinimumContentsLength(18);
  mode_ = new QComboBox(this);
  mode_->setObjectName(QStringLiteral("shortcutMode"));
  for (const auto& [label, value] : std::vector<std::pair<QString, QString>>{{tr("Auto"), QString()}, {tr("Toggle"), QStringLiteral("toggle")},
                                                                            {tr("Hold"), QStringLiteral("momentary")}, {tr("Trigger"), QStringLiteral("trigger")},
                                                                            {tr("Set to max"), QStringLiteral("set")},
                                                                            {tr("Value (faders)"), QStringLiteral("value")}, {tr("Relative (encoders)"), QStringLiteral("relative")}})
    mode_->addItem(label, value);
  assign_ = new QPushButton(tr("Learn"), this);
  assign_->setObjectName(QStringLiteral("shortcutAssign"));
  assign_->setCheckable(true);
  row->addWidget(target_, 1);
  row->addWidget(mode_);
  row->addWidget(assign_);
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
  layout->addWidget(table_, 1);
  remove_ = new QPushButton(tr("Remove"), this);
  remove_->setObjectName(QStringLiteral("shortcutRemove"));
  layout->addWidget(remove_);

  connect(assign_, &QPushButton::toggled, this, [this](bool on) {
    capturing_ = on;
    dmxLast_.clear();
    const QString source = source_->currentData().toString();
    const QString what = source == QLatin1String("osc") ? tr("Send an OSC message") : source == QLatin1String("dmx") ? tr("Move a DMX channel")
                       : source == QLatin1String("midi") ? tr("Move a MIDI control or press a note") : tr("Press the key");
    if (on && source == QLatin1String("midi")) emit midiWanted();
    hint_->setText(on ? tr("%1 for %2 (Escape cancels).").arg(what, target_->currentText()) : QString());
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
    target_->addItem(tr("%1 › Clear").arg(text(layer->find("name"))), QStringLiteral("action/layer/%1/clear").arg(state_.selectedLayerId));
  }
  for (int column = 0; column < state_.columns(); ++column) target_->addItem(tr("Trigger column %1").arg(column + 1), QStringLiteral("action/column/%1").arg(column));
  target_->addItem(tr("Clear all layers"), QStringLiteral("action/composition/clear"));
  const int index = target_->findData(keep);
  if (index >= 0) target_->setCurrentIndex(index);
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
