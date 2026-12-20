#include "prolink_panel.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QPushButton>
#include <QSettings>
#include <QUuid>
#include <QVBoxLayout>

#include <cmath>

#include "logic/track_triggers.h"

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

ProLinkPanel::ProLinkPanel(EngineConnection& engine, ProjectState& state, QWidget* parent) : QWidget(parent), engine_(engine), state_(state), follow_(state) {
  setObjectName(QStringLiteral("prolinkPanel"));
  auto* layout = new QVBoxLayout(this);
  auto* row = new QHBoxLayout();
  join_ = new QCheckBox(tr("Join as"), this);
  join_->setObjectName(QStringLiteral("prolinkJoin"));
  number_ = new QSpinBox(this);
  number_->setObjectName(QStringLiteral("prolinkNumber"));
  number_->setRange(1, 15);
  number_->setValue(std::clamp(QSettings().value(QStringLiteral("prolink/number"), 5).toInt(), 1, 15));
  number_->setPrefix(tr("player "));
  number_->setButtonSymbols(QAbstractSpinBox::NoButtons);
  number_->setToolTip(tr("The player number PrismVJ uses on the network. Pick one no CDJ uses."));
  row->addWidget(join_);
  row->addWidget(number_);
  row->addStretch(1);
  beat_ = new QLabel(this);
  beat_->setObjectName(QStringLiteral("prolinkBeat"));
  beat_->setMinimumWidth(40);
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
  players_->setSelectionMode(QAbstractItemView::SingleSelection);
  players_->setSelectionBehavior(QAbstractItemView::SelectRows);
  players_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
  players_->horizontalHeader()->setStretchLastSection(true);
  players_->setFixedHeight(100);
  layout->addWidget(players_);
  const auto option = [&](const QString& label, const char* name, const QString& setting, bool& value, const QString& tip) {
    auto* out = new QCheckBox(label, this);
    out->setObjectName(QLatin1String(name));
    out->setToolTip(tip);
    value = QSettings().value(setting, value).toBool();
    out->setChecked(value);
    connect(out, &QCheckBox::toggled, this, [setting, &value](bool on) { value = on; QSettings().setValue(setting, on); });
    layout->addWidget(out);
    return out;
  };
  tempo_ = option(tr("Follow the master tempo"), "prolinkTempo", QStringLiteral("prolink/tempo"), follow_.tempo, tr("The composition takes the tempo and the beat of the player that is master."));
  onAir_ = option(tr("Triggers need \"on air\""), "prolinkOnAir", QStringLiteral("prolink/onAir"), follow_.requireOnAir, tr("Track triggers wait until the mixer has the player's channel open. Needs a DJM mixer on the network."));
  map_ = new QPushButton(tr("Map track to selected clip"), this);
  map_->setObjectName(QStringLiteral("prolinkMap"));
  map_->setToolTip(tr("Plays the selected clip whenever the track of the chosen player plays."));
  layout->addWidget(map_);
  triggers_ = new QTableWidget(0, 5, this);
  triggers_->setObjectName(QStringLiteral("prolinkTriggers"));
  triggers_->setHorizontalHeaderLabels({tr("Track"), tr("Clip"), tr("Sync"), tr("Stop"), tr("Offset")});
  triggers_->horizontalHeaderItem(2)->setToolTip(tr("The clip follows the track's position and pitch"));
  triggers_->horizontalHeaderItem(3)->setToolTip(tr("The clip stops with the track"));
  triggers_->horizontalHeaderItem(4)->setToolTip(tr("Seconds added to the track's position"));
  triggers_->verticalHeader()->hide();
  triggers_->setSelectionBehavior(QAbstractItemView::SelectRows);
  triggers_->setSelectionMode(QAbstractItemView::SingleSelection);
  triggers_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
  triggers_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  triggers_->setFixedHeight(100);
  layout->addWidget(triggers_);
  remove_ = new QPushButton(tr("Remove trigger"), this);
  remove_->setObjectName(QStringLiteral("prolinkTriggerRemove"));
  layout->addWidget(remove_);
  connect(map_, &QPushButton::clicked, this, [this] {
    // The chosen player, or the only one there is.
    const int row = players_->rowCount() == 1 ? 0 : players_->currentRow();
    const json::Value* list = snapshot_.find("players");
    if (row < 0 || !list || !list->isArray() || row >= static_cast<int>(list->asArray().size())) { emit problem(QStringLiteral("prolink:map"), tr("Choose a player first.")); return; }
    const json::Value* number = list->asArray()[static_cast<std::size_t>(row)].find("number");
    mapTrack(number && number->isNumber() ? static_cast<int>(number->asNumber()) : 0);
  });
  connect(remove_, &QPushButton::clicked, this, [this] {
    const json::Value* list = state_.project().find("trackTriggers");
    const int row = triggers_->currentRow();
    if (row < 0 || !list || !list->isArray() || row >= static_cast<int>(list->asArray().size())) return;
    json::Array next = list->asArray();
    follow_.drop(text(next[static_cast<std::size_t>(row)].find("id")).toStdString());
    next.erase(next.begin() + row);
    setTriggers(next);
  });
  connect(triggers_, &QTableWidget::cellChanged, this, [this](int row, int column) {
    const json::Value* list = state_.project().find("trackTriggers");
    if (updating_ || column < 2 || !list || !list->isArray() || row >= static_cast<int>(list->asArray().size())) return;
    json::Array next = list->asArray();
    json::Object rule = next[static_cast<std::size_t>(row)].asObject();
    const QTableWidgetItem* item = triggers_->item(row, column);
    if (column == 4) rule["offset"] = item->text().trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toDouble();
    else rule[column == 2 ? "sync" : "stopWithTrack"] = item->checkState() == Qt::Checked;
    if (column == 2 && item->checkState() != Qt::Checked) follow_.drop(rule["id"].asString());  // runs by itself from here
    next[static_cast<std::size_t>(row)] = rule;
    setTriggers(next);
  });
  connect(&state_, &ProjectState::structureChanged, this, &ProLinkPanel::refreshTriggers);
  refreshTriggers();

  connect(join_, &QCheckBox::toggled, this, [this](bool on) { if (!updating_) setJoined(on); });
  connect(&engine_, &EngineConnection::event, this, [this](int type, const json::Value& body) {
    if (type == static_cast<int>(protocol::Event::ProLinkState)) applySnapshot(body);
    else if (type == static_cast<int>(protocol::Event::ProLinkBeat)) { applyBeat(body); follow_.beat(body, now()); }
  });
  connect(&engine_, &EngineConnection::disconnected, this, [this] { applySnapshot(json::Object{{"running", false}}); });
}

void ProLinkPanel::restore() {
  if (qEnvironmentVariableIsEmpty("PRISM_UI_TEST") && QSettings().value(QStringLiteral("prolink/joined")).toBool()) setJoined(true);
}

bool ProLinkPanel::mapTrack(int number) {
  const json::Value* list = snapshot_.find("players");
  const json::Value* player = nullptr;
  if (list && list->isArray()) for (const json::Value& item : list->asArray()) if (const json::Value* n = item.find("number"); n && n->isNumber() && static_cast<int>(n->asNumber()) == number) player = &item;
  const json::Value* trackId = player ? player->find("trackId") : nullptr;
  if (!trackId || !trackId->isNumber() || trackId->asNumber() <= 0) { emit problem(QStringLiteral("prolink:map"), tr("That player has no track loaded.")); return false; }
  const std::string layerId = state_.selectedLayerId.toStdString(), clipId = state_.selectedClipId;
  const json::Value* clip = state_.clip(layerId, clipId);
  if (!clip) { emit problem(QStringLiteral("prolink:map"), tr("Select the clip to play for this track first.")); return false; }
  const json::Value* track = player->find("track");
  const auto field = [&](const char* key) { return track && track->isObject() ? text(track->find(key)).toStdString() : std::string(); };
  const json::Value rule = json::Object{{"id", QUuid::createUuid().toString(QUuid::Id128).toStdString()}, {"title", field("title")}, {"artist", field("artist")}, {"trackId", *trackId},
                                        {"clipId", clipId}, {"sync", true}, {"offset", 0}, {"stopWithTrack", true}};
  const json::Value* rules = state_.project().find("trackTriggers");
  json::Array next = rules && rules->isArray() ? rules->asArray() : json::Array{};
  const std::string label = logic::trackLabel(rule);
  next.erase(std::remove_if(next.begin(), next.end(), [&](const json::Value& other) { return text(other.find("clipId")).toStdString() == clipId && logic::trackLabel(other) == label; }), next.end());
  next.push_back(rule);
  setTriggers(next);
  emit mapped(tr("%1 now plays %2.").arg(QString::fromStdString(label), text(clip->find("name"))));
  return true;
}

void ProLinkPanel::setTriggers(const json::Array& list) {
  state_.setCompositionValue("trackTriggers", logic::normalizeTrackTriggers(list));
  refreshTriggers();
}

void ProLinkPanel::refreshTriggers() {
  updating_ = true;
  const json::Value* list = state_.project().find("trackTriggers");
  const json::Array none;
  const json::Array& rules = list && list->isArray() ? list->asArray() : none;
  triggers_->setRowCount(static_cast<int>(rules.size()));
  for (int row = 0; row < static_cast<int>(rules.size()); ++row) {
    const json::Value& rule = rules[static_cast<std::size_t>(row)];
    const std::string clipId = text(rule.find("clipId")).toStdString(), layerId = ProLinkFollow::layerOf(state_, clipId);
    const json::Value *clip = layerId.empty() ? nullptr : state_.clip(layerId, clipId), *layer = layerId.empty() ? nullptr : state_.layer(layerId);
    const QString names[2] = {QString::fromStdString(logic::trackLabel(rule)), clip ? tr("%1 · %2").arg(text(clip->find("name")), text(layer->find("name"))) : tr("(clip removed)")};
    for (int column = 0; column < 2; ++column) {
      auto* item = new QTableWidgetItem(names[column]);
      item->setFlags(item->flags() & ~Qt::ItemIsEditable);
      item->setToolTip(names[column]);
      triggers_->setItem(row, column, item);
    }
    for (int column = 2; column < 4; ++column) {
      const json::Value* on = rule.find(column == 2 ? "sync" : "stopWithTrack");
      auto* item = new QTableWidgetItem();
      item->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
      item->setCheckState(!on || !on->isBool() || on->asBool() ? Qt::Checked : Qt::Unchecked);
      triggers_->setItem(row, column, item);
    }
    const json::Value* offset = rule.find("offset");
    triggers_->setItem(row, 4, new QTableWidgetItem(QString::number(offset && offset->isNumber() ? offset->asNumber() : 0)));
  }
  remove_->setEnabled(!rules.empty());
  updating_ = false;
}

void ProLinkPanel::setJoined(bool joined) {
  if (!engine_.connected()) {
    emit problem(QStringLiteral("prolink:engine"), tr("Pro DJ Link needs the engine."));
    applySnapshot(json::Object{{"running", false}});
    return;
  }
  if (startOptions.isObject() && startOptions.asObject().empty()) {
    QSettings().setValue(QStringLiteral("prolink/joined"), joined);
    QSettings().setValue(QStringLiteral("prolink/number"), number_->value());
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
  snapshot_ = snapshot;
  follow_.setSnapshot(snapshot, now());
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
