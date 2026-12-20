#include "control_outputs.h"

#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QSettings>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "logic/osc.h"
#include "output/dmx.h"
#include "rows.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double num(const json::Value* v, double fallback = 0) { return v && v->isNumber() ? v->asNumber() : fallback; }
bool flag(const json::Value* v) { return v && v->isBool() && v->asBool(); }
}  // namespace

ControlOutputs::ControlOutputs(ProjectState& state, QWidget* parent) : QWidget(parent), state_(state) {
  setObjectName(QStringLiteral("controlOutputs"));
  auto* layout = new QVBoxLayout(this);
  dmx_ = new QCheckBox(tr("Send DMX"), this);
  dmx_->setObjectName(QStringLiteral("dmxSend"));
  protocol_ = new QComboBox(this);
  protocol_->setObjectName(QStringLiteral("dmxProtocol"));
  protocol_->addItem(QStringLiteral("Art-Net"), QStringLiteral("artnet"));
  protocol_->addItem(QStringLiteral("sACN"), QStringLiteral("sacn"));
  host_ = new QLineEdit(this);
  host_->setObjectName(QStringLiteral("dmxHost"));
  host_->setToolTip(tr("The address to send to. Art-Net: 255.255.255.255 reaches every device on the network. sACN: empty is multicast."));
  auto* row = new QHBoxLayout();
  row->addWidget(dmx_);
  row->addWidget(protocol_, 1);
  layout->addLayout(row);
  auto* to = new QHBoxLayout();
  to->addWidget(new QLabel(tr("to"), this));
  to->addWidget(host_, 1);
  layout->addLayout(to);
  fixtures_ = new QListWidget(this);
  fixtures_->setObjectName(QStringLiteral("dmxFixtures"));
  fixtures_->setToolTip(tr("Each fixture samples a rectangle of the composition as a grid of lamps."));
  fixtures_->setFixedHeight(70);
  layout->addWidget(fixtures_);
  auto* buttons = new QHBoxLayout();
  add_ = new QPushButton(tr("Add fixture"), this);
  add_->setObjectName(QStringLiteral("dmxAdd"));
  remove_ = new QPushButton(tr("Remove"), this);
  remove_->setObjectName(QStringLiteral("dmxRemove"));
  buttons->addWidget(add_);
  buttons->addWidget(remove_);
  layout->addLayout(buttons);
  fields_ = new Rows(this);
  layout->addWidget(fields_);

  QSettings settings;
  osc_ = new QCheckBox(tr("Send OSC feedback"), this);
  osc_->setObjectName(QStringLiteral("oscSend"));
  osc_->setToolTip(tr("OSC shortcuts with feedback send their value (0 to 1) to this address when it changes."));
  osc_->setChecked(settings.value(QStringLiteral("osc/output")).toBool());
  oscHost_ = new QLineEdit(settings.value(QStringLiteral("osc/outputHost"), QStringLiteral("127.0.0.1")).toString(), this);
  oscHost_->setObjectName(QStringLiteral("oscHost"));
  oscPort_ = new QSpinBox(this);
  oscPort_->setObjectName(QStringLiteral("oscPort"));
  oscPort_->setRange(1, 65535);
  oscPort_->setValue(settings.value(QStringLiteral("osc/outputPort"), 7001).toInt());
  auto* osc = new QHBoxLayout();
  oscPort_->setButtonSymbols(QAbstractSpinBox::NoButtons);
  oscPort_->setFixedWidth(54);
  osc->addWidget(new QLabel(tr("to"), this));
  osc->addWidget(oscHost_, 1);
  osc->addWidget(oscPort_);
  layout->addWidget(osc_);
  layout->addLayout(osc);
  const auto keep = [this] {
    QHostAddress address;
    if (!address.setAddress(oscHost_->text().trimmed()) || address.protocol() != QAbstractSocket::IPv4Protocol) oscHost_->setText(QStringLiteral("127.0.0.1"));
    QSettings now;
    now.setValue(QStringLiteral("osc/output"), osc_->isChecked());
    now.setValue(QStringLiteral("osc/outputHost"), oscHost_->text().trimmed());
    now.setValue(QStringLiteral("osc/outputPort"), oscPort_->value());
    emit oscChanged();
  };
  connect(osc_, &QCheckBox::toggled, this, keep);
  connect(oscHost_, &QLineEdit::editingFinished, this, keep);
  connect(oscPort_, &QSpinBox::valueChanged, this, keep);

  connect(dmx_, &QCheckBox::toggled, this, [this](bool on) {
    if (updating_) return;
    dmxActive_ = on;
    json::Object next = config().asObject();
    next["enabled"] = on;
    save(next);
  });
  connect(protocol_, &QComboBox::currentIndexChanged, this, [this] {
    if (updating_) return;
    json::Object next = config().asObject();
    next["protocol"] = protocol_->currentData().toString().toStdString();
    next.erase("host");  // each protocol has its own usual address and port
    next.erase("port");
    save(next);
  });
  connect(host_, &QLineEdit::editingFinished, this, [this] {
    if (updating_ || host_->text().trimmed() == text(config().find("host"))) return;
    json::Object next = config().asObject();
    next["host"] = host_->text().trimmed().toStdString();
    save(next);
  });
  connect(add_, &QPushButton::clicked, this, [this] {
    json::Object next = config().asObject();
    json::Array universes = next["lumiverses"].asArray(), list = next["fixtures"].asArray();
    if (universes.empty()) universes.push_back(json::Object{{"id", "lumiverse-1"}, {"name", "Lumiverse 1"}, {"universe", next["protocol"].asString() == "sacn" ? 1 : 0}});
    const json::Value& project = state_.project();
    list.push_back(json::Object{{"id", "fixture-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString()}, {"name", tr("Fixture %1").arg(list.size() + 1).toStdString()},
                                {"lumiverseId", *universes[0].find("id")}, {"startChannel", 1},
                                {"rect", json::Object{{"x", 0}, {"y", 0}, {"width", num(project.find("width"), 1920)}, {"height", num(project.find("height"), 1080)}}},
                                {"columns", 8}, {"rows", 1}, {"channels", "rgb"}, {"order", "row-major"}});
    next["lumiverses"] = universes;
    next["fixtures"] = list;
    save(next);
    fixtures_->setCurrentRow(fixtures_->count() - 1);
  });
  connect(remove_, &QPushButton::clicked, this, [this] {
    const int row = fixtures_->currentRow();
    json::Object next = config().asObject();
    json::Array list = next["fixtures"].asArray();
    if (row < 0 || row >= static_cast<int>(list.size())) return;
    list.erase(list.begin() + row);
    next["fixtures"] = list;
    save(next);
  });
  connect(fixtures_, &QListWidget::currentRowChanged, this, [this] { if (!updating_) showFixture(); });
  connect(&state_, &ProjectState::structureChanged, this, [this] { refresh(); if (dmxActive_) emit dmxChanged(); });
  refresh();
}

json::Value ControlOutputs::config() const {
  const json::Value* stored = state_.project().find("dmx");
  return output::normalizeDmxConfig(stored ? *stored : json::Value());
}

json::Value ControlOutputs::dmxRequest() const {
  const json::Value now = config();
  return json::Object{{"config", now}, {"enabled", dmxActive_ && flag(now.find("enabled"))}};
}

void ControlOutputs::setDmxActive(bool on) {
  dmxActive_ = on;
  refresh();
}

void ControlOutputs::save(json::Object next) {
  const int row = fixtures_->currentRow();
  state_.setCompositionValue("dmx", output::normalizeDmxConfig(next));
  refresh();
  if (fixtures_->count()) fixtures_->setCurrentRow(std::clamp(row, 0, fixtures_->count() - 1));
  emit dmxChanged();
}

void ControlOutputs::refresh() {
  updating_ = true;
  const json::Value now = config();
  dmx_->setChecked(dmxActive_ && flag(now.find("enabled")));
  protocol_->setCurrentIndex(std::max(0, protocol_->findData(text(now.find("protocol")))));
  host_->setText(text(now.find("host")));
  host_->setPlaceholderText(tr("multicast"));
  const int row = fixtures_->currentRow();
  fixtures_->clear();
  for (const json::Value& fixture : now.find("fixtures")->asArray()) fixtures_->addItem(text(fixture.find("name")));
  if (fixtures_->count()) fixtures_->setCurrentRow(std::clamp(row, 0, fixtures_->count() - 1));
  updating_ = false;
  showFixture();
}

// One value of the chosen fixture. A universe is a Lumiverse of its own.
void ControlOutputs::setFixture(const char* key, const json::Value& value) {
  if (updating_) return;
  const int row = fixtures_->currentRow();
  json::Object next = config().asObject();
  json::Array list = next["fixtures"].asArray(), universes = next["lumiverses"].asArray();
  if (row < 0 || row >= static_cast<int>(list.size())) return;
  json::Object fixture = list[static_cast<std::size_t>(row)].asObject();
  const std::string name = key;
  if (name == "universe") {
    auto found = std::find_if(universes.begin(), universes.end(), [&](const json::Value& item) { return num(item.find("universe"), -1) == value.asNumber(); });
    if (found == universes.end()) {
      universes.push_back(json::Object{{"id", "lumiverse-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString()}, {"name", "Universe " + std::to_string(static_cast<int>(value.asNumber()))}, {"universe", value}});
      found = universes.end() - 1;
    }
    fixture["lumiverseId"] = *found->find("id");
    next["lumiverses"] = universes;
  } else if (name == "x" || name == "y" || name == "width" || name == "height") {
    json::Object rect = fixture["rect"].asObject();
    rect[name] = value;
    fixture["rect"] = rect;
  } else fixture[name] = value;
  list[static_cast<std::size_t>(row)] = fixture;
  next["fixtures"] = list;
  state_.setCompositionValue("dmx", output::normalizeDmxConfig(next));
  if (name == "name") fixtures_->item(row)->setText(text(&value));
  emit dmxChanged();
}

void ControlOutputs::showFixture() {
  fields_->clear();
  const json::Value now = config();
  const json::Array& list = now.find("fixtures")->asArray();
  const int row = fixtures_->currentRow();
  remove_->setEnabled(row >= 0);
  if (row < 0 || row >= static_cast<int>(list.size())) return;
  const json::Value& fixture = list[static_cast<std::size_t>(row)];
  double universe = 0;
  for (const json::Value& item : now.find("lumiverses")->asArray()) if (text(item.find("id")) == text(fixture.find("lumiverseId"))) universe = num(item.find("universe"));
  auto* name = new QLineEdit(text(fixture.find("name")), fields_);
  name->setObjectName(QStringLiteral("fixture:name"));
  name->setMaxLength(64);
  connect(name, &QLineEdit::editingFinished, this, [this, name] { if (!name->text().trimmed().isEmpty()) setFixture("name", name->text().trimmed().toStdString()); });
  fields_->addRow(tr("Name"), name);
  const auto number = [&](const char* key, double value, int low, int high) {
    auto* box = new QSpinBox(fields_);
    box->setObjectName(QStringLiteral("fixture:") + QLatin1String(key));
    box->setRange(low, high);
    box->setValue(static_cast<int>(std::lround(value)));
    box->setKeyboardTracking(false);
    box->setButtonSymbols(QAbstractSpinBox::NoButtons);
    connect(box, &QSpinBox::valueChanged, this, [this, key](int to) { setFixture(key, to); });
    return box;
  };
  const auto pair = [&](const QString& label, QWidget* a, QWidget* b) {
    auto* both = new QHBoxLayout();
    both->addWidget(a, 1);
    if (b) both->addWidget(b, 1);
    fields_->addRow(label, both);
  };
  const json::Value* rect = fixture.find("rect");
  const bool sacn = text(now.find("protocol")) == QLatin1String("sacn");
  pair(tr("Universe, ch."), number("universe", universe, sacn ? 1 : 0, sacn ? 63999 : 32767), number("startChannel", num(fixture.find("startChannel")), 1, 512));
  pair(tr("Position"), number("x", num(rect->find("x")), -65536, 65536), number("y", num(rect->find("y")), -65536, 65536));
  pair(tr("Size"), number("width", num(rect->find("width")), 1, 65536), number("height", num(rect->find("height")), 1, 65536));
  pair(tr("Columns, rows"), number("columns", num(fixture.find("columns")), 1, 1024), number("rows", num(fixture.find("rows")), 1, 1024));
  const auto choice = [&](const char* key, const std::vector<std::pair<QString, QString>>& options) {
    auto* box = new QComboBox(fields_);
    box->setObjectName(QStringLiteral("fixture:") + QLatin1String(key));
    for (const auto& [label, value] : options) box->addItem(label, value);
    if (box->findData(text(fixture.find(key))) < 0) box->addItem(text(fixture.find(key)), text(fixture.find(key)));
    box->setCurrentIndex(box->findData(text(fixture.find(key))));
    connect(box, &QComboBox::currentIndexChanged, this, [this, key, box] { setFixture(key, box->currentData().toString().toStdString()); });
    return box;
  };
  std::vector<std::pair<QString, QString>> layouts;
  for (const char* id : {"rgb", "grb", "bgr", "rgbw", "rgba", "w", "dimmer-rgb"}) layouts.push_back({QString::fromLatin1(id).toUpper(), QString::fromLatin1(id)});
  fields_->addRow(tr("Channels"), choice("channels", layouts));
  fields_->addRow(tr("Order"), choice("order", {{tr("Rows"), QStringLiteral("row-major")}, {tr("Rows, snaking"), QStringLiteral("snake")}, {tr("Columns"), QStringLiteral("column-major")}, {tr("Columns, snaking"), QStringLiteral("column-snake")}}));
}

int ControlOutputs::sendOsc(const std::vector<json::Value>& messages) {
  if (!osc_->isChecked()) return 0;
  const QHostAddress host(oscHost_->text().trimmed());
  int sent = 0;
  for (const json::Value& message : messages) {
    const std::vector<std::uint8_t> packet = logic::encodeOSC(*message.find("address"), *message.find("args"));
    if (socket_.writeDatagram(reinterpret_cast<const char*>(packet.data()), static_cast<qint64>(packet.size()), host, static_cast<quint16>(oscPort_->value())) > 0) ++sent;
  }
  return sent;
}

}  // namespace prism::ui
