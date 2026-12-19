#include "prolink_panel.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QVBoxLayout>

#include <cmath>

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
bool flag(const json::Value* v) { return v && v->isBool() && v->asBool(); }
QString number(const json::Value* v, int decimals, const QString& none = QStringLiteral("–")) {
  return v && v->isNumber() ? QString::number(v->asNumber(), 'f', decimals) : none;
}
// m:ss.t from seconds.
QString clock(double seconds) {
  const int tenths = static_cast<int>(std::floor(std::max(0.0, seconds) * 10));
  return QStringLiteral("%1:%2.%3").arg(tenths / 600).arg((tenths / 10) % 60, 2, 10, QLatin1Char('0')).arg(tenths % 10);
}
const QStringList kColumns{QObject::tr("Player"), QObject::tr("Name"), QObject::tr("State"), QObject::tr("BPM"), QObject::tr("Pitch"),
                           QObject::tr("Beat"), QObject::tr("Position"), QObject::tr("Track"), QObject::tr("Flags")};
}  // namespace

ProLinkPanel::ProLinkPanel(EngineConnection& engine, QWidget* parent) : QWidget(parent), engine_(engine) {
  setObjectName(QStringLiteral("prolinkPanel"));
  auto* layout = new QVBoxLayout(this);
  auto* row = new QHBoxLayout();
  join_ = new QCheckBox(tr("Join Pro DJ Link"), this);
  join_->setObjectName(QStringLiteral("prolinkJoin"));
  number_ = new QSpinBox(this);
  number_->setObjectName(QStringLiteral("prolinkNumber"));
  number_->setRange(1, 15);
  number_->setValue(5);
  number_->setPrefix(tr("Device "));
  number_->setToolTip(tr("The player number PrismVJ uses on the network. Pick one no CDJ uses."));
  row->addWidget(join_);
  row->addWidget(number_);
  row->addStretch(1);
  beat_ = new QLabel(this);
  beat_->setObjectName(QStringLiteral("prolinkBeat"));
  beat_->setMinimumWidth(110);
  row->addWidget(beat_);
  layout->addLayout(row);
  status_ = new QLabel(tr("Not on the network"), this);
  status_->setObjectName(QStringLiteral("prolinkStatus"));
  layout->addWidget(status_);
  players_ = new QTableWidget(0, static_cast<int>(kColumns.size()), this);
  players_->setObjectName(QStringLiteral("prolinkPlayers"));
  players_->setHorizontalHeaderLabels(kColumns);
  players_->verticalHeader()->hide();
  players_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  players_->setSelectionMode(QAbstractItemView::NoSelection);
  players_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
  players_->horizontalHeader()->setStretchLastSection(true);
  layout->addWidget(players_, 1);

  connect(join_, &QCheckBox::toggled, this, [this](bool on) { if (!updating_) setJoined(on); });
  connect(&engine_, &EngineConnection::event, this, [this](int type, const json::Value& body) {
    if (type == static_cast<int>(protocol::Event::ProLinkState)) applySnapshot(body);
    else if (type == static_cast<int>(protocol::Event::ProLinkBeat)) applyBeat(body);
  });
  connect(&engine_, &EngineConnection::disconnected, this, [this] { applySnapshot(json::Object{{"running", false}}); });
}

void ProLinkPanel::setJoined(bool joined) {
  if (!engine_.connected()) {
    emit problem(QStringLiteral("prolink:engine"), tr("Pro DJ Link needs the engine."));
    applySnapshot(json::Object{{"running", false}});
    return;
  }
  if (!joined) {
    engine_.request(protocol::Command::ProLinkStop, json::Object{}, [this](bool, const json::Value& result, const QString&) { applySnapshot(result); });
    return;
  }
  json::Object options = startOptions.isObject() ? startOptions.asObject() : json::Object{};
  options["number"] = number_->value();
  number_->setEnabled(false);
  engine_.request(protocol::Command::ProLinkStart, options, [this](bool ok, const json::Value& result, const QString& error) {
    if (!ok) {
      emit problem(QStringLiteral("prolink:") + error, error);
      applySnapshot(json::Object{{"running", false}});
      return;
    }
    applySnapshot(result);
  });
}

void ProLinkPanel::applySnapshot(const json::Value& snapshot) {
  const bool running = flag(snapshot.find("running"));
  updating_ = true;
  join_->setChecked(running);
  number_->setEnabled(!running);
  updating_ = false;
  if (!running) {
    status_->setText(tr("Not on the network"));
    players_->setRowCount(0);
    beat_->clear();
    return;
  }
  const json::Value* devices = snapshot.find("devices");
  const int deviceCount = devices && devices->isArray() ? static_cast<int>(devices->asArray().size()) : 0;
  status_->setText(flag(snapshot.find("joined"))
                       ? tr("On the network at %1 · %n device(s)", nullptr, deviceCount).arg(text(snapshot.find("address")))
                       : tr("Waiting for players…"));
  const json::Value* players = snapshot.find("players");
  const json::Array none;
  const json::Array& list = players && players->isArray() ? players->asArray() : none;
  players_->setRowCount(static_cast<int>(list.size()));
  for (int row = 0; row < static_cast<int>(list.size()); ++row) {
    const json::Value& player = list[static_cast<std::size_t>(row)];
    const json::Value* track = player.find("track");
    QString title = track && track->isObject() ? text(track->find("title")) : QString();
    if (track && track->isObject() && !text(track->find("artist")).isEmpty()) title = text(track->find("artist")) + QStringLiteral(" – ") + title;
    if (title.isEmpty() && !text(player.find("lookupError")).isEmpty()) title = tr("(%1)").arg(text(player.find("lookupError")));
    QStringList flags;
    if (flag(player.find("master"))) flags << tr("master");
    if (flag(player.find("onAir"))) flags << tr("on air");
    if (flag(player.find("sync"))) flags << tr("sync");
    const json::Value* beatInBar = player.find("beatInBar");
    const QStringList cells{number(player.find("number"), 0), text(player.find("name")), text(player.find("playState")), number(player.find("bpm"), 2),
                            number(player.find("pitch"), 2, QStringLiteral("0.00")) + QLatin1Char('%'),
                            number(player.find("beat"), 0) + (beatInBar && beatInBar->isNumber() && beatInBar->asNumber() > 0 ? QStringLiteral(" (%1/4)").arg(beatInBar->asNumber()) : QString()),
                            clock(player.find("position") && player.find("position")->isNumber() ? player.find("position")->asNumber() : 0) +
                                (flag(player.find("precise")) ? QString() : QStringLiteral(" ~")),
                            title, flags.join(QStringLiteral(", "))};
    for (int column = 0; column < cells.size(); ++column) {
      auto* item = players_->item(row, column);
      if (!item) { item = new QTableWidgetItem(); players_->setItem(row, column, item); }
      item->setText(cells[column]);
    }
  }
}

void ProLinkPanel::applyBeat(const json::Value& beat) {
  const json::Value* bar = beat.find("beatInBar");
  const json::Value* player = beat.find("player");
  beat_->setText(tr("● %1/4 · %2 BPM").arg(number(bar, 0), number(beat.find("bpm"), 1)) + (flag(beat.find("master")) ? tr(" · master") : QString()));
  beat_->setToolTip(tr("Last beat from player %1").arg(number(player, 0)));
}

}  // namespace prism::ui
