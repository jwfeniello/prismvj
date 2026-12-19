#include "controllers.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSettings>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "logic/model.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double number(const json::Value* v, double fallback = 0) { return v && v->isNumber() ? v->asNumber() : fallback; }
bool flag(const json::Value* v) { return v && v->isBool() && v->asBool(); }
}  // namespace

Controllers::Controllers(ProjectState& state, MidiIo& midi, std::function<double()> now, QObject* parent) : QObject(parent), state_(state), midi_(midi), now_(std::move(now)) {
  const QStringList off = QSettings().value(QStringLiteral("midi/controllersDisabled")).toStringList();
  disabled_ = QSet<QString>(off.begin(), off.end());
  output = [this](const QString& device, const std::vector<std::uint8_t>& bytes) { return midi_.send(device, bytes); };
  connect(&midi_, &MidiIo::devicesChanged, this, [this] { scan(midi_.inputs(), midi_.outputs()); });
}

void Controllers::scan(const QStringList& inputs, const QStringList& outputs) {
  const auto ports = [this](const QStringList& names, const QString& kind) {
    std::vector<logic::MidiPortInfo> out;
    for (const QString& name : names) {
      const int uid = uids_.try_emplace(kind + name, static_cast<int>(uids_.size()) + 1).first->second;
      out.push_back({uid, name.toStdString(), name.toStdString(), true, true});
    }
    return out;
  };
  manager_.scan(ports(inputs, QStringLiteral("i:")), ports(outputs, QStringLiteral("o:")));
}

bool Controllers::handle(const std::vector<std::uint8_t>& bytes, const QString& device) {
  return manager_.handle(std::vector<double>(bytes.begin(), bytes.end()), device.toStdString());
}

void Controllers::sync() {
  if (!manager_.devices().empty()) manager_.sync();
}

void Controllers::scroll(const QString& key, int rows, int columns) {
  if (logic::ApcDevice* device = manager_.find(key.toStdString())) manager_.scroll(*device, rows, columns);
}

void Controllers::setModelEnabled(const QString& model, bool on) {
  if (on == modelEnabled(model)) return;
  // Its LEDs go dark while it may still be written to.
  if (!on) manager_.setEnabled(model.toStdString(), false);
  if (on) disabled_.remove(model); else disabled_.insert(model);
  if (on) manager_.setEnabled(model.toStdString(), true);
  QSettings().setValue(QStringLiteral("midi/controllersDisabled"), QStringList(disabled_.begin(), disabled_.end()));
  emit changed();
}

json::Value Controllers::clipsOf(const json::Value& layer) {
  json::Array out;
  for (int column = 0; column < state_.columns(); ++column) {
    const json::Value* clip = state_.clipAt(layer, column);
    out.push_back(clip ? *clip : json::Value());
  }
  return out;
}

json::Value Controllers::selection() {
  return json::Object{{"layerId", state_.selectedLayerId.toStdString()}, {"clipId", state_.selectedClipId.empty() ? json::Value() : json::Value(state_.selectedClipId)}};
}

json::Value Controllers::findClip(const json::Value& clipId) {
  const json::Value* clip = clipId.isString() ? state_.clip(state_.selectedLayerId.toStdString(), clipId.asString()) : nullptr;
  return clip ? *clip : json::Value();
}

bool Controllers::send(int outputUid, const std::vector<double>& message) {
  for (const auto& [name, uid] : uids_)
    if (uid == outputUid) {
      std::vector<std::uint8_t> bytes;
      for (double value : message) bytes.push_back(static_cast<std::uint8_t>(static_cast<int>(value) & 0xff));
      return output(name.mid(2), bytes);
    }
  return false;
}

std::string Controllers::nowText() { return std::to_string(now_() * 1000); }

// controllerSetParam(): a path like "layer/<id>/opacity" and 0..1 over its range.
void Controllers::setParam(const std::string& path, double normalized) {
  const QStringList parts = QString::fromStdString(path).split(QLatin1Char('/'));
  if (parts.size() < 2) return;
  const std::string scope = parts[0].toStdString(), key = parts.last().toStdString();
  const std::string owner = scope == "layer" ? ProjectState::layerPath(parts[1].toStdString()) : std::string();
  const json::Value* value = state_.ownerValue(owner);
  if (!value) return;
  const json::Value param = logic::ownerParam(scope, *value, key);
  if (param.isNull()) return;
  const double min = number(param.find("min")), max = number(param.find("max"), 1);
  const double next = min + (max - min) * std::clamp(normalized, 0.0, 1.0);
  state_.setOwnerProperty(owner, scope, key, text(param.find("type")) == QLatin1String("bool") ? json::Value(next >= 0.5) : json::Value(next));
}

void Controllers::tap() {
  const double t = now_();
  if (!taps_.empty() && t - taps_.back() > 2) taps_.clear();
  taps_.push_back(t);
  if (taps_.size() > 6) taps_.erase(taps_.begin());
  if (taps_.size() > 1) state_.setOwnerProperty("", "composition", "bpm", std::clamp(60 * static_cast<double>(taps_.size() - 1) / (t - taps_.front()), 20.0, 300.0));
}

void Controllers::action(const std::string& name, json::Array args) {
  const auto arg = [&](std::size_t i) { return i < args.size() ? &args[i] : nullptr; };
  const auto id = [&](std::size_t i) { return text(arg(i)).toStdString(); };
  if (name == "clip") {
    if (flag(arg(2))) state_.trigger(id(0), id(1), now_(), id(3));
    else state_.release(id(0), id(1), id(3));
  } else if (name == "column") {
    const int column = static_cast<int>(number(arg(0)));
    if (flag(arg(1))) { lastColumn_ = column; state_.triggerColumn(column, now_(), id(2)); }
    else state_.releaseColumn(column, id(2));
  } else if (name == "stepColumn") {
    const int count = std::max(1, state_.columns()), step = static_cast<int>(number(arg(0)));
    lastColumn_ = ((lastColumn_ < 0 ? (step > 0 ? -1 : count) : lastColumn_) + step + count) % count;
    state_.triggerColumn(lastColumn_, now_());
  } else if (name == "clearLayer") state_.stopLayer(id(0));
  else if (name == "clearAll") {
    for (const json::Value* layer : state_.layersTopDown()) state_.stopLayer(layer->find("id")->asString());
  } else if (name == "selectLayer") emit layerSelected(text(arg(0)));
  else if (name == "selectClip") emit clipSelected(text(arg(0)), text(arg(1)));
  else if (name == "setParam") setParam(id(0), number(arg(1)));
  else if (name == "adjust") {
    // A change in the parameter's own units.
    const QStringList parts = text(arg(0)).split(QLatin1Char('/'));
    const std::string key = parts.last().toStdString();
    const json::Value* owner = state_.ownerValue(std::string());
    const json::Value param = owner ? logic::ownerParam("composition", *owner, key) : json::Value();
    if (param.isNull()) return;
    const double min = number(param.find("min")), max = number(param.find("max"), 1);
    setParam(id(0), (std::clamp(number(owner->find(key)) + number(arg(1)), min, max) - min) / std::max(1e-9, max - min));
  } else if (name == "setBus") state_.setOwnerValue(ProjectState::layerPath(id(0)), "group", id(1));
  else if (name == "dashboard") {
    const std::string scope = id(0);
    const std::string owner = scope == "composition" ? std::string() : scope == "layer" ? ProjectState::layerPath(id(1)) : state_.clipPath(state_.selectedLayerId.toStdString(), id(1));
    state_.turnDial(owner, scope, static_cast<int>(number(arg(2))), std::clamp(number(arg(3)), 0.0, 1.0));
  } else if (name == "setPaused") state_.setPaused(flag(arg(0)));
  else if (name == "resync") state_.resync(now_());
  else if (name == "tap") tap();
  else if (name == "nudgeBpm") state_.setOwnerProperty("", "composition", "bpm", std::round(std::clamp(number(state_.project().find("bpm"), 120) + number(arg(0)), 20.0, 300.0) * 100) / 100);
  else if (name == "toggleBlackout") state_.setOwnerProperty("", "composition", "blackout", !flag(state_.project().find("blackout")));
  else if (name == "toggleRecording") emit recordToggled();
  else if (name == "selectDeck") {
    const auto decks = state_.decks();
    const auto index = static_cast<std::size_t>(number(arg(0)));
    if (index < decks.size()) emit deckSelected(QString::fromStdString(decks[index].first));
  }
  // selectComposition: the composition is always in the inspector here.
}

// ---------------------------------------------------------------- panel

ControllersPanel::ControllersPanel(Controllers& controllers, QWidget* parent) : QWidget(parent), controllers_(controllers) {
  layout_ = new QVBoxLayout(this);
  auto* help = new QLabel(tr("<b>APC40 / APC20</b><br>Pads mirror the clip bank: amber is a clip, green plays, blinking is queued; an empty pad clears its layer, "
                             "Shift + pad selects. The row below triggers columns, Scene Launch clears a layer. Strips: fader is opacity, Track Select selects, "
                             "Activator bypasses, Solo, and Record Arm puts the layer on crossfader bus A, B or none. "
                             "APC40 knobs turn the dashboard dials of the composition and of the selected clip or layer."), this);
  help->setWordWrap(true);
  help->setTextFormat(Qt::RichText);
  layout_->addWidget(help);
  layout_->addStretch(1);
  // Changes can come in bursts and from this panel's own buttons.
  auto* later = new QTimer(this);
  later->setSingleShot(true);
  connect(later, &QTimer::timeout, this, &ControllersPanel::refresh);
  connect(&controllers_, &Controllers::changed, later, [later] { later->start(0); });
  refresh();
}

void ControllersPanel::refresh() {
  if (list_) { layout_->removeWidget(list_); list_->hide(); list_->deleteLater(); }
  list_ = new QWidget(this);
  layout_->insertWidget(0, list_);
  auto* rows = new QVBoxLayout(list_);
  rows->setContentsMargins(0, 0, 0, 0);
  const json::Value status = controllers_.status();
  if (status.asArray().empty()) {
    auto* none = new QLabel(tr("No controller found. Turn on MIDI input in Preferences and connect an Akai APC40 (first generation) or APC20; it is set up by itself."), list_);
    none->setWordWrap(true);
    rows->addWidget(none);
  }
  for (const json::Value& device : status.asArray()) {
    const QString key = text(device.find("key")), model = text(device.find("model"));
    auto* on = new QCheckBox(text(device.find("name")), list_);
    on->setObjectName(QStringLiteral("controller:") + key);
    on->setChecked(flag(device.find("enabled")));
    connect(on, &QCheckBox::toggled, this, [this, model](bool enabled) { controllers_.setModelEnabled(model, enabled); });
    rows->addWidget(on);
    const json::Value* window = device.find("window");
    rows->addWidget(new QLabel(!flag(device.find("connected")) ? tr("Input only: no output port, so its lights stay dark.")
                               : flag(device.find("hostMode")) ? tr("Host mode: PrismVJ lights the pads.") : tr("It did not take the setup message and stays in its generic mode."), list_));
    auto* line = new QHBoxLayout;
    line->addWidget(new QLabel(tr("Layers %1–%2, columns %3–%4").arg(number(window->find("top"))).arg(number(window->find("bottom"))).arg(number(window->find("firstColumn"))).arg(number(window->find("lastColumn"))), list_), 1);
    for (const auto& [icon, tip, down, right] : {std::tuple{QStringLiteral("▲"), tr("Higher layers"), -1, 0}, {QStringLiteral("▼"), tr("Lower layers"), 1, 0},
                                                 {QStringLiteral("◀"), tr("Previous columns"), 0, -1}, {QStringLiteral("▶"), tr("Next columns"), 0, 1}}) {
      auto* button = new QToolButton(list_);
      button->setText(icon);
      button->setToolTip(tip);
      connect(button, &QToolButton::clicked, this, [this, key, down = down, right = right] { controllers_.scroll(key, down, right); });
      line->addWidget(button);
    }
    rows->addLayout(line);
  }
}

}  // namespace prism::ui
