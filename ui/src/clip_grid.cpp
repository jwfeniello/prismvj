#include "clip_grid.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QDrag>
#include <QHelpEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QToolTip>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <utility>

#include "logic/registry.h"
#include "param_control.h"
#include "theme.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double num(const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }
bool flag(const json::Value* v) { return v && v->isBool() && v->asBool(); }
QString q(const std::string& s) { return QString::fromStdString(s); }
constexpr int kTag = 18;  // the M, A and V handles
constexpr double kLongest = 10;  // seconds a layer's transition lasts at most
// A fader that lies down.
void across(QPainter& painter, const QRect& box, double value, const QString& tag) {
  painter.fillRect(box, theme::kTrough);
  const int at = box.x() + static_cast<int>(std::lround(std::clamp(value, 0.0, 1.0) * (box.width() - kTag)));
  painter.fillRect(QRect(box.x(), box.y(), at - box.x(), box.height()), theme::kFill);
  const QRect handle(at, box.y(), kTag, box.height());
  painter.fillRect(handle, theme::kVideo);
  painter.setFont(theme::font(0.82));
  painter.setPen(Qt::white);
  painter.drawText(handle, Qt::AlignCenter, tag);
}
}  // namespace

ClipGrid::ClipGrid(ProjectState& state, QWidget* parent) : QAbstractScrollArea(parent), state_(state) {
  setObjectName(QStringLiteral("clipGrid"));
  setFrameShape(QFrame::NoFrame);
  setFocusPolicy(Qt::ClickFocus);
  viewport()->setMouseTracking(true);
  viewport()->setAcceptDrops(true);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
  verticalScrollBar()->setSingleStep(kRow / 3);
  horizontalScrollBar()->setSingleStep(kPitch);
  connect(&state_, &ProjectState::edited, viewport(), QOverload<>::of(&QWidget::update));
}

// ---------------------------------------------------------------- layout

void ClipGrid::rebuild() {
  lines_.clear();
  layers_.clear();
  columns_ = state_.columns();
  int y = 0;
  std::string above;
  for (const json::Value* layer : state_.layersTopDown()) {
    const std::string id = text(layer->find("id")).toStdString(), groupId = text(layer->find("groupId")).toStdString();
    const json::Value* group = state_.group(groupId);
    if (group && groupId != above) { lines_.push_back({groupId, true, y, -1}); y += kGroup; }
    above = group ? groupId : std::string();
    if (group && flag(group->find("collapsed"))) continue;
    lines_.push_back({id, false, y, static_cast<int>(layers_.size())});
    layers_.push_back(id);
    y += kRow;
  }
  height_ = y;
  updateBars();
  viewport()->update();
}

void ClipGrid::updateBars() {
  verticalScrollBar()->setPageStep(viewport()->height() - kTop);
  verticalScrollBar()->setRange(0, std::max(0, height_ - 4 - (viewport()->height() - kTop)));
  horizontalScrollBar()->setPageStep(viewport()->width() - first());
  horizontalScrollBar()->setRange(0, std::max(0, columns_ * kPitch - 2 - (viewport()->width() - first())));
}

void ClipGrid::resizeEvent(QResizeEvent* event) {
  QAbstractScrollArea::resizeEvent(event);
  updateBars();
}

void ClipGrid::setView(const View& view) {
  view_ = view;
  hover_ = pressed_ = {};
  updateBars();
  viewport()->update();
}

const json::Value* ClipGrid::playing(int row) const {
  const std::string active = state_.activeClip(layerAt(row));
  return active.empty() ? nullptr : state_.clip(layerAt(row), active);
}

void ClipGrid::refreshPlayback() {
  changed_ = false;
  drawn_ = playbackState();
  viewport()->update();
}

std::string ClipGrid::playbackState() const {
  std::string out = state_.selectedLayerId.toStdString() + '|' + state_.selectedClipId;
  for (const std::string& id : state_.selectedClips) out += ',' + id;
  for (const std::string& layer : layers_) {
    const json::Value playing = state_.layerState(layer);
    out += '|';
    if (!playing.isObject()) continue;
    for (const char* key : {"clipId", "pendingClipId"}) out += text(playing.find(key)).toStdString() + '/';
  }
  return out;
}

void ClipGrid::followPlayback() {
  if (changed_ || playbackState() != drawn_) { refreshPlayback(); return; }
  for (int row = 0; row < rowCount(); ++row) {
    if (state_.activeClip(layerAt(row)).empty()) continue;
    const QRect art = partRect(row, Part::Current);
    viewport()->update(QRect(art.x(), art.bottom() - 1, art.width(), 3));
    if (view_.transport) viewport()->update(partRect(row, Part::Playhead));
  }
}

void ClipGrid::setLevel(double level) {
  if (std::abs(level - level_) < 0.004) return;
  level_ = level;
  viewport()->update(QRect(kHead + extra(), 0, 4, viewport()->height()));
}

void ClipGrid::setThumbnail(const QString& clipId, const QImage& picture) {
  pictures_[clipId] = QPixmap::fromImage(picture);
  viewport()->update();
}

std::string ClipGrid::layerAt(int row) const { return row >= 0 && row < rowCount() ? layers_[static_cast<std::size_t>(row)] : std::string(); }

const json::Value* ClipGrid::clipIn(int row, int column) const {
  const json::Value* layer = state_.layer(layerAt(row));
  return layer && column >= 0 && column < columns_ ? state_.clipAt(*layer, column) : nullptr;
}

std::string ClipGrid::clipAt(int row, int column) const {
  const json::Value* clip = clipIn(row, column);
  return clip ? text(clip->find("id")).toStdString() : std::string();
}

QString ClipGrid::layerName(int row) const {
  const json::Value* layer = state_.layer(layerAt(row));
  return layer ? text(layer->find("name")) : QString();
}

QString ClipGrid::clipName(int row, int column) const {
  const json::Value* clip = clipIn(row, column);
  return clip ? text(clip->find("name")) : QString();
}

QString ClipGrid::slotState(int row, int column) {
  const std::string clip = clipAt(row, column);
  return clip.empty() ? QStringLiteral("empty") : state_.activeClip(layerAt(row)) == clip ? QStringLiteral("playing") : QStringLiteral("loaded");
}

QColor ClipGrid::slotColor(int row, int column) const {
  const json::Value* clip = clipIn(row, column);
  if (!clip) return theme::kButton;
  if (const QColor label(text(clip->find("labelColor"))); label.isValid()) return label;
  return theme::kButton;
}

const ClipGrid::Line* ClipGrid::lineOf(int row) const {
  for (const Line& line : lines_) if (!line.group && line.row == row) return &line;
  return nullptr;
}

QRect ClipGrid::columnRect(int column) const { return {first() + column * kPitch - horizontalScrollBar()->value(), 0, kSlot, kName - 1}; }

QRect ClipGrid::partRect(int row, Part part, int column) const {
  const Line* line = lineOf(row);
  if (!line) return {};
  const int y = kTop + line->y - verticalScrollBar()->value(), x = first() + column * kPitch - horizontalScrollBar()->value(), name = y + kArt + 1;
  switch (part) {
    case Part::Eject: return {0, y, 39, kArt};
    case Part::Bypass: return {41, y, 39, 41};
    case Part::Solo: return {82, y, 39, 41};
    case Part::Blend: return {41, y + 43, 80, 21};
    case Part::Name: return {0, name, 121, kName};
    case Part::Av: return {123, y, view_.audio ? 20 : 31, kArt};
    case Part::Volume: return view_.audio ? QRect(145, y, 20, kArt) : QRect();
    case Part::Opacity: return view_.audio ? QRect(167, y, 20, kArt) : QRect(156, y, 31, kArt);
    case Part::Backward: return view_.transport ? QRect(277, y, 30, 20) : QRect();
    case Part::Pause: return view_.transport ? QRect(309, y, 30, 20) : QRect();
    case Part::Forward: return view_.transport ? QRect(341, y, 30, 20) : QRect();
    case Part::Playhead: return view_.transport ? QRect(277, y + 22, 94, 19) : QRect();
    case Part::TransitionTime: return view_.transitions ? QRect(277, y + 43, 94, 21) : QRect();
    case Part::TransitionMode: return view_.transitions ? QRect(277, name, 94, kName) : QRect();
    case Part::BusA: return {123, name, 32, kName};
    case Part::BusB: return {155, name, 32, kName};
    case Part::Current: return {189, y, 86, kArt};
    case Part::CurrentName: return {189, name, 86, kName};
    case Part::Slot: return {x, y, kSlot, kArt};
    case Part::SlotName: return {x, name, kSlot, kName};
    default: return {};
  }
}

ClipGrid::Hit ClipGrid::hitTest(const QPoint& at) const {
  if (at.y() < kTop - 3) {
    if (at.x() >= first()) {
      const int column = (at.x() - first() + horizontalScrollBar()->value()) / kPitch;
      return column < columns_ ? Hit{Part::Column, -1, column, {}} : Hit{};
    }
    if (at.x() >= 82 && at.x() < 101) return {Part::MasterEject, -1, -1, {}};
    if (at.x() >= 102 && at.x() < 121) return {Part::MasterBypass, -1, -1, {}};
    if (at.x() >= 123 && at.x() < 187) return {Part::MasterLevel, -1, -1, {}};
    if (at.x() >= 189 && at.x() < 275) return {Part::MasterSpeed, -1, -1, {}};
    return {};
  }
  for (const Line& line : lines_) {
    const int y = kTop + line.y - verticalScrollBar()->value();
    if (at.y() < y || at.y() >= y + (line.group ? kGroup : kRow)) continue;
    if (line.group) {
      Hit hit{Part::None, -1, -1, line.id};
      if (at.x() < 18) hit.part = Part::Fold;
      else if (at.x() < 121) hit.part = Part::Name;
      else if (at.x() >= 123 && at.x() < 143) hit.part = Part::Eject;
      else if (at.x() >= 145 && at.x() < 165) hit.part = Part::Bypass;
      else if (at.x() >= 167 && at.x() < 187) hit.part = Part::Solo;
      else if (at.x() >= 189 && at.x() < 275) hit.part = Part::Opacity;
      else if (at.x() >= first()) {
        hit.column = (at.x() - first() + horizontalScrollBar()->value()) / kPitch;
        hit.part = hit.column < columns_ ? Part::GroupColumn : Part::None;
      }
      return hit;
    }
    if (at.x() >= first()) {
      const int column = (at.x() - first() + horizontalScrollBar()->value()) / kPitch;
      if (column >= columns_) return {Part::None, line.row, -1, {}};
      return {partRect(line.row, Part::SlotName, column).contains(at) ? Part::SlotName : Part::Slot, line.row, column, {}};
    }
    for (const Part part : {Part::Eject, Part::Bypass, Part::Solo, Part::Blend, Part::Name, Part::Av, Part::Volume, Part::Opacity, Part::BusA, Part::BusB, Part::Current, Part::CurrentName, Part::Backward, Part::Pause, Part::Forward, Part::Playhead, Part::TransitionTime, Part::TransitionMode})
      if (partRect(line.row, part).contains(at)) return {part, line.row, -1, {}};
    return {Part::None, line.row, -1, {}};
  }
  return {};
}

QString ClipGrid::shortcutAt(const QPoint& at) const {
  const Hit hit = hitTest(at);
  const QString group = QStringLiteral("group/%1/").arg(q(hit.group)), layer = QStringLiteral("layer/%1/").arg(q(layerAt(hit.row)));
  if (!hit.group.empty())
    switch (hit.part) {
      case Part::Eject: return QStringLiteral("action/") + group + QStringLiteral("clear");
      case Part::Bypass: return group + QStringLiteral("bypass");
      case Part::Solo: return group + QStringLiteral("solo");
      case Part::Opacity: return group + QStringLiteral("opacity");
      default: return {};
    }
  switch (hit.part) {
    case Part::MasterEject: return QStringLiteral("action/composition/clear");
    case Part::MasterBypass: return QStringLiteral("composition/bypass");
    case Part::MasterLevel: return QStringLiteral("composition/av");
    case Part::MasterSpeed: return QStringLiteral("composition/speed");
    case Part::Column: return QStringLiteral("action/column/%1").arg(hit.column);
    case Part::Eject: return QStringLiteral("action/") + layer + QStringLiteral("clear");
    case Part::Bypass: return layer + QStringLiteral("bypass");
    case Part::Solo: return layer + QStringLiteral("solo");
    case Part::Av: return layer + QStringLiteral("av");
    case Part::Volume: return layer + QStringLiteral("volume");
    case Part::Opacity: return layer + QStringLiteral("opacity");
    case Part::TransitionTime: return layer + QStringLiteral("transition");
    case Part::Slot: case Part::SlotName: {
      const std::string clip = clipAt(hit.row, hit.column);
      return clip.empty() ? QString() : QStringLiteral("action/clip/%1/trigger").arg(q(clip));
    }
    default: return {};
  }
}

// ---------------------------------------------------------------- painting

void ClipGrid::button(QPainter& painter, const QRect& box, const QString& label, bool on, bool hover, double scale) const {
  painter.fillRect(box, on ? theme::kAccent : hover ? theme::kHover : theme::kButton);
  if (label.isEmpty()) return;
  if (label == QStringLiteral("✕")) { theme::drawIcon(painter, box, theme::Icon::Cross, theme::kText, 10 * scale); return; }
  painter.setFont(theme::font(scale));
  painter.setPen(on ? theme::kOnAccent : theme::kText);
  painter.drawText(box, Qt::AlignCenter, label);
}

void ClipGrid::paintPicture(QPainter& painter, const QRect& box, const json::Value& clip) const {
  painter.fillRect(box, theme::kEmptySlot);
  // 16:9 in the middle, as the picture is.
  const QRect frame(box.x(), box.y() + 8, box.width(), box.width() * 9 / 16);
  const auto found = pictures_.constFind(text(clip.find("id")));
  painter.fillRect(frame, Qt::black);
  const QByteArray wave = waves_.value(text(clip.find("id")));
  struct Wave {  // last, over the picture
    QPainter& painter; const QRect& box; const QByteArray& peaks;
    ~Wave() { if (!peaks.isEmpty()) theme::drawWave(painter, QRectF(box.x() + 13, box.y() + 29, box.width() - 26, 27), peaks, QColor(0xf2, 0x83, 0xa9)); }
  } over{painter, box, wave};
  if (found != pictures_.constEnd()) {
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QSize size = found->size().scaled(frame.size(), Qt::KeepAspectRatio);
    painter.drawPixmap(QRect(QPoint(frame.x() + (frame.width() - size.width()) / 2, frame.y() + (frame.height() - size.height()) / 2), size), *found);
    return;
  }
  // No picture (yet): what it is.
  const QString kind = text(clip.find("kind")), source = text(clip.find("source"));
  const bool sound = kind == QLatin1String("audio");
  if (sound && !wave.isEmpty()) return;
  painter.setPen(sound ? theme::kAudio.lighter(130) : QColor(0x60, 0x60, 0x60));
  painter.setFont(theme::font(0.8));
  painter.drawText(frame, Qt::AlignCenter, (kind == QLatin1String("source") ? source : kind).toUpper());
}

void ClipGrid::paintEvent(QPaintEvent* event) {
  painting_ = event->region();
  QPainter painter(viewport());
  const int width = viewport()->width(), height = viewport()->height(), scrolled = horizontalScrollBar()->value();
  painter.fillRect(viewport()->rect(), theme::kBack);
  const json::Value& project = state_.project();
  const auto hovered = [&](Part part, int row, int column = -1) { return hover_.part == part && hover_.row == row && hover_.column == column && hover_.group.empty(); };

  // Rows under the heads.
  painter.save();
  painter.setClipRect(0, kTop - 1, width, height - kTop + 1);
  int bottom = kTop;
  for (const Line& line : lines_) {
    const int y = kTop + line.y - verticalScrollBar()->value();
    bottom = y + (line.group ? kGroup : kRow);
    if (bottom < kTop || y > height) continue;
    if (!painting_.intersects(QRect(0, y - 1, width, bottom - y + 1))) continue;
    if (line.group) { if (const json::Value* group = state_.group(line.id)) paintGroup(painter, line, *group); continue; }
    const json::Value* layer = state_.layer(line.id);
    if (!layer) continue;
    painter.save();
    painter.setClipRect(first() - 1, kTop - 1, width, height, Qt::IntersectClip);
    if (painting_.intersects(QRect(first() - 1, y - 1, width, kRow + 1))) paintSlots(painter, line, *layer);
    painter.restore();
    if (painting_.intersects(QRect(0, y - 1, first() - 1, kRow + 1))) paintLayer(painter, line, *layer);
  }
  // Nothing there, and past the last column.
  painter.setClipRect(first() - 1, kTop - 1, width, height);
  for (int y = bottom; y < height; y += kRow)
    for (int x = first() - scrolled % kPitch; x < width; x += kPitch) painter.fillRect(QRect(x, y, kSlot, kArt + 1 + kName), theme::kBeyond);
  painter.restore();

  // The composition's row.
  if (painting_.intersects(QRect(0, 0, width, kTop))) {
  button(painter, {0, 0, 80, kName - 1}, tr("Composition"), false, false, 0.96);
  button(painter, {82, 0, 19, kName - 1}, QStringLiteral("✕"), false, hover_.part == Part::MasterEject, 0.95);
  button(painter, {102, 0, 19, kName - 1}, QStringLiteral("B"), flag(project.find("bypass")), hover_.part == Part::MasterBypass, 0.86);
  across(painter, {123, 0, 64, kName - 1}, num(project.find("av"), 1), QStringLiteral("M"));
  across(painter, {189, 0, 86, kName - 1}, num(project.find("speed"), 1) / 4, QStringLiteral("S"));
  painter.save();
  painter.setClipRect(first() - 1, 0, width, kTop);
  for (int column = scrolled / kPitch; columnRect(column).x() < width; ++column) {
    const QRect box = columnRect(column);
    if (column < columns_) button(painter, box, tr("Column %1").arg(column + 1), column == activeColumn_, hovered(Part::Column, -1, column));
    else painter.fillRect(box, theme::kBeyond);
  }
  painter.restore();
  }

  // The master level, beside the strips.
  painter.fillRect(QRect(kHead + extra() + 1, 0, 2, height), QColor(0x2b, 0x1d, 0x24));
  const int lit = static_cast<int>(std::lround(std::clamp(level_, 0.0, 1.0) * height));
  painter.fillRect(QRect(kHead + extra() + 1, height - lit, 2, lit), QColor(0xb8, 0x74, 0x92));
}

void ClipGrid::paintLayer(QPainter& painter, const Line& line, const json::Value& layer) {
  const int row = line.row;
  const auto hovered = [&](Part part) { return hover_.part == part && hover_.row == row; };
  const auto box = [&](Part part) { return partRect(row, part); };
  const bool selected = state_.selectedLayerId == q(line.id);
  button(painter, box(Part::Eject), QStringLiteral("✕"), false, hovered(Part::Eject), 1.3);
  button(painter, box(Part::Bypass), QStringLiteral("B"), flag(layer.find("bypass")), hovered(Part::Bypass), 1.05);
  button(painter, box(Part::Solo), QStringLiteral("S"), flag(layer.find("solo")), hovered(Part::Solo), 1.05);

  const QRect blend = box(Part::Blend);
  painter.fillRect(blend, hovered(Part::Blend) ? theme::kHover : theme::kButton);
  painter.setFont(theme::font(1.02));
  painter.setPen(theme::kText);
  painter.drawText(blend.adjusted(6, 0, -16, 0), Qt::AlignVCenter | Qt::AlignLeft, painter.fontMetrics().elidedText(BlendBox::label(text(layer.find("blend")).isEmpty() ? QStringLiteral("normal") : text(layer.find("blend"))), Qt::ElideRight, blend.width() - 22));
  theme::triangle(painter, QRectF(blend.right() - 13, blend.y(), 10, blend.height()), true, QColor(0x6a, 0x6a, 0x6a));

  const QRect name = box(Part::Name);
  painter.fillRect(name, selected ? theme::kAccent : hovered(Part::Name) ? theme::kHover : theme::kButton);
  if (!state_.groupOf(line.id).empty()) painter.fillRect(QRect(0, name.y() - kArt - 1, 2, kArt + 1 + kName), theme::kVideo);
  painter.setFont(theme::font());
  painter.setPen(selected ? theme::kOnAccent : theme::kText);
  painter.drawText(name.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, painter.fontMetrics().elidedText((flag(layer.find("locked")) ? QStringLiteral("🔒 ") : QString()) + text(layer.find("name")), Qt::ElideRight, name.width() - 8));

  // The faders: the letter rides on the value.
  for (const auto& [part, key, tag, color] : {std::tuple{Part::Av, "av", QStringLiteral("M"), QColor(0x3f, 0x3f, 0x3f)}, {Part::Volume, "volume", QStringLiteral("A"), theme::kAudio}, {Part::Opacity, "opacity", QStringLiteral("V"), theme::kVideo}}) {
    const QRect track = box(part);
    if (track.isEmpty()) continue;
    const double value = std::clamp(num(layer.find(key), 1), 0.0, 1.0);
    const QRect handle(track.x(), track.y() + static_cast<int>(std::lround((1 - value) * (track.height() - kTag))), track.width(), kTag);
    painter.fillRect(track, theme::kTrough);
    painter.fillRect(QRect(track.x(), handle.bottom() + 1, track.width(), track.bottom() - handle.bottom()), theme::kFill);
    painter.fillRect(handle, hovered(part) ? color.lighter(120) : color);
    painter.setFont(theme::font(0.82));
    painter.setPen(theme::kText);
    painter.drawText(handle, Qt::AlignCenter, tag);
  }
  const QString bus = text(layer.find("group"));
  button(painter, box(Part::BusA), QStringLiteral("A"), bus == QLatin1String("A"), hovered(Part::BusA), 0.86);
  button(painter, box(Part::BusB), QStringLiteral("B"), bus == QLatin1String("B"), hovered(Part::BusB), 0.86);

  // What plays now, with where it is.
  const std::string active = state_.activeClip(line.id);
  const json::Value* clip = nullptr;
  for (int column = 0; column < columns_ && !clip && !active.empty(); ++column)
    if (const json::Value* item = state_.clipAt(layer, column); item && text(item->find("id")) == q(active)) clip = item;
  const QRect art = box(Part::Current), label = box(Part::CurrentName);
  if (clip) paintPicture(painter, art, *clip);
  else painter.fillRect(art, theme::kEmptySlot);
  const bool clipSelected = clip && selected && active == state_.selectedClipId;
  painter.fillRect(label, clipSelected ? theme::kAccent : theme::kButton);
  if (clip) {
    if (const auto at = state_.clipPosition(line.id, active)) painter.fillRect(QRect(art.x(), art.bottom() - 1, static_cast<int>(std::lround(*at * art.width())), 3), QColor(0x49, 0x8b, 0x72));
    painter.setFont(theme::font());
    painter.setPen(clipSelected ? theme::kOnAccent : theme::kText);
    painter.drawText(label.adjusted(5, 0, -3, 0), Qt::AlignVCenter | Qt::AlignLeft, painter.fontMetrics().elidedText(text(clip->find("name")), Qt::ElideRight, label.width() - 8));
  }
  if (view_.transport) {
    const bool paused = clip && flag(clip->find("paused")), back = clip && num(clip->find("direction"), 1) < 0, random = clip && flag(clip->find("random"));
    for (const Part part : {Part::Backward, Part::Pause, Part::Forward}) {
      const bool on = clip && (part == Part::Pause ? paused : !paused && !random && back == (part == Part::Backward));
      const QRect place = box(part);
      button(painter, place, QString(), on, hovered(part));
      painter.setPen(Qt::NoPen);
      painter.setBrush(on ? theme::kOnAccent : theme::kText);
      const QPoint middle = place.center();
      if (part == Part::Pause) { painter.fillRect(QRect(middle.x() - 4, middle.y() - 4, 3, 9), painter.brush()); painter.fillRect(QRect(middle.x() + 1, middle.y() - 4, 3, 9), painter.brush()); continue; }
      const int point = part == Part::Forward ? 5 : -5;
      painter.setRenderHint(QPainter::Antialiasing);
      painter.drawPolygon(QPolygonF{QPointF(middle.x() + point, middle.y() + 0.5), QPointF(middle.x() - point + (point > 0 ? 1 : -1), middle.y() - 4.5), QPointF(middle.x() - point + (point > 0 ? 1 : -1), middle.y() + 5.5)});
      painter.setRenderHint(QPainter::Antialiasing, false);
    }
    const QRect track = box(Part::Playhead);
    const double at = clip ? state_.clipPosition(line.id, active).value_or(0) : 0;
    painter.fillRect(track, theme::kTrough);
    const int x = track.x() + static_cast<int>(std::lround(std::clamp(at, 0.0, 1.0) * (track.width() - 2)));
    painter.fillRect(QRect(track.x(), track.y(), x - track.x(), track.height()), QColor(0x2b, 0x52, 0x44));
    if (clip) painter.fillRect(QRect(x, track.y(), 2, track.height()), theme::kAccent);
  }
  if (view_.transitions) {
    across(painter, box(Part::TransitionTime), num(layer.find("transition"), 0) / kLongest, QStringLiteral("T"));
    const QRect mode = box(Part::TransitionMode);
    const QString id = text(layer.find("transitionMode"));
    painter.fillRect(mode, hovered(Part::TransitionMode) ? theme::kHover : theme::kButton);
    painter.setFont(theme::font(0.9));
    painter.setPen(theme::kText);
    painter.drawText(mode.adjusted(5, 0, -16, 0), Qt::AlignVCenter | Qt::AlignLeft, painter.fontMetrics().elidedText(id == QLatin1String("random") ? tr("Random") : BlendBox::label(id.isEmpty() ? QStringLiteral("normal") : id), Qt::ElideRight, mode.width() - 21));
    theme::triangle(painter, QRectF(mode.right() - 13, mode.y(), 10, mode.height()), true, QColor(0x6a, 0x6a, 0x6a));
  }
  if (drop_.row == row && drop_.column < 0 && drop_.part != Part::None) {
    painter.setPen(QPen(theme::kAccent, 2));
    painter.drawRect(QRect(1, art.y() + 1, kHead - 3, kArt + kName - 1));
  }
}

void ClipGrid::paintSlots(QPainter& painter, const Line& line, const json::Value& layer) {
  const int row = line.row, width = viewport()->width();
  const std::string active = state_.activeClip(line.id);
  const json::Value playing = state_.layerState(line.id);
  const std::string pending = playing.isObject() ? text(playing.find("pendingClipId")).toStdString() : std::string();
  const bool here = state_.selectedLayerId == q(line.id);
  for (int column = horizontalScrollBar()->value() / kPitch; partRect(row, Part::Slot, column).x() < width; ++column) {
    const QRect art = partRect(row, Part::Slot, column), name = partRect(row, Part::SlotName, column);
    if (!painting_.intersects(art.united(name).adjusted(-1, -1, 1, 1))) continue;
    if (column >= columns_) { painter.fillRect(QRect(art.topLeft(), name.bottomRight()), theme::kBeyond); continue; }
    const json::Value* clip = state_.clipAt(layer, column);
    const bool hovered = hover_.row == row && hover_.column == column;
    if (!clip) {
      painter.fillRect(art, hovered ? QColor(0x21, 0x21, 0x1f) : theme::kEmptySlot);
      painter.fillRect(name, hovered ? theme::kHover : theme::kButton);
    } else {
      const std::string id = text(clip->find("id")).toStdString();
      const bool on = id == active, chosen = here && state_.isSelected(id);
      const QColor label(text(clip->find("labelColor")));
      paintPicture(painter, art, *clip);
      QColor back = chosen ? theme::kAccent : label.isValid() ? label : hovered && hover_.part == Part::SlotName ? theme::kHover : theme::kButton;
      painter.fillRect(name, back);
      painter.setFont(theme::font());
      painter.setPen(back.lightness() > 130 ? theme::kOnAccent : theme::kText);
      painter.drawText(name.adjusted(5, 0, -3, 0), Qt::AlignVCenter | Qt::AlignLeft, painter.fontMetrics().elidedText(text(clip->find("name")), Qt::ElideRight, name.width() - 8));
      if (chosen && label.isValid()) painter.fillRect(QRect(name.x(), name.bottom() - 2, name.width(), 3), label);
      if (flag(clip->find("persistent"))) {
        const QRect badge(art.right() - 14, art.y() + 2, 12, 12);
        painter.fillRect(badge, theme::kAccent);
        painter.setFont(theme::font(0.8, true));
        painter.setPen(theme::kOnAccent);
        painter.drawText(badge, Qt::AlignCenter, QStringLiteral("P"));
      }
      if (const json::Value* covered = state_.coveredAt(layer, column)) {
        const QRect small = coveredRect(row, column);
        painter.fillRect(small.adjusted(-1, -1, 1, 1), QColor(0xa7, 0xd7, 0xc2));
        painter.fillRect(small, QColor(0x24, 0x2b, 0x28));
        if (const auto found = pictures_.constFind(text(covered->find("id"))); found != pictures_.constEnd()) painter.drawPixmap(small, *found, QRect((found->width() - found->height()) / 2, 0, found->height(), found->height()));
        else { painter.setFont(theme::font()); painter.setPen(theme::kText); painter.drawText(small, Qt::AlignCenter, text(covered->find("name")).left(1)); }
      }
      if (on || id == pending) {
        painter.setPen(QPen(theme::kAccent, 2, on ? Qt::SolidLine : Qt::DashLine));
        painter.drawRect(art.adjusted(1, 1, -1, -1));
      }
    }
    if (drop_.row == row && drop_.column == column) {
      painter.setPen(QPen(theme::kAccent, 2));
      painter.drawRect(QRect(art.topLeft(), name.bottomRight()).adjusted(1, 1, -1, -1));
    }
  }
  if (flag(layer.find("locked"))) painter.fillRect(QRect(first(), partRect(row, Part::Slot).y(), width, kArt + 1 + kName), QColor(0, 0, 0, 90));
}

void ClipGrid::paintGroup(QPainter& painter, const Line& line, const json::Value& group) {
  const int y = kTop + line.y - verticalScrollBar()->value(), high = kGroup - 4;
  const bool selected = state_.groupOf(state_.selectedLayerId.toStdString()) == line.id;
  painter.fillRect(QRect(0, y, 121, high), theme::kVideoHead);
  theme::triangle(painter, QRectF(4, y, 12, high), !flag(group.find("collapsed")), theme::kText);
  painter.setFont(theme::font(1, selected));
  painter.setPen(theme::kText);
  painter.drawText(QRect(20, y, 99, high), Qt::AlignVCenter | Qt::AlignLeft, painter.fontMetrics().elidedText(text(group.find("name")), Qt::ElideRight, 98));
  button(painter, {123, y, 20, high}, QStringLiteral("✕"), false, false, 0.9);
  button(painter, {145, y, 20, high}, QStringLiteral("B"), flag(group.find("bypass")), false, 0.86);
  button(painter, {167, y, 20, high}, QStringLiteral("S"), flag(group.find("solo")), false, 0.86);
  const QRect track(189, y, 86, high);
  const int at = track.x() + static_cast<int>(std::lround(std::clamp(num(group.find("opacity"), 1), 0.0, 1.0) * (track.width() - kTag)));
  painter.fillRect(track, theme::kTrough);
  painter.fillRect(QRect(track.x(), y, at - track.x(), high), theme::kFill);
  button(painter, {at, y, kTag, high}, QString());
  painter.fillRect(QRect(at, y, kTag, high), theme::kVideo);
  painter.setFont(theme::font(0.82));
  painter.setPen(theme::kText);
  painter.drawText(QRect(at, y, kTag, high), Qt::AlignCenter, QStringLiteral("V"));
  painter.save();
  painter.setClipRect(QRect(first() - 1, kTop - 1, viewport()->width(), viewport()->height()), Qt::IntersectClip);
  for (int column = 0; column < columns_; ++column) {
    const QRect box(columnRect(column).x(), y, kSlot, high);
    painter.fillRect(box, hover_.group == line.id && hover_.column == column ? theme::kHover : QColor(0x24, 0x43, 0x3a));
    painter.setPen(theme::kText);
    painter.setFont(theme::font(0.9));
    painter.drawText(box, Qt::AlignCenter, QString::number(column + 1));
  }
  painter.restore();
}

// ---------------------------------------------------------------- mouse

void ClipGrid::dragFader(const QPoint& at) {
  const auto along = [](double position, double from, double length) { return std::clamp((position - from) / length, 0.0, 1.0); };
  if (pressed_.part == Part::MasterLevel) { state_.setOwnerProperty("", "composition", "av", along(at.x() - kTag / 2, 123, 64 - kTag)); return; }
  if (pressed_.part == Part::MasterSpeed) { state_.setOwnerProperty("", "composition", "speed", std::max(0.1, std::round(along(at.x() - kTag / 2, 189, 86 - kTag) * 400) / 100)); return; }
  if (!pressed_.group.empty()) { state_.setGroupValue(pressed_.group, "opacity", along(at.x() - kTag / 2, 189, 86 - kTag)); return; }
  const QRect track = partRect(pressed_.row, pressed_.part);
  if (pressed_.part == Part::Playhead) { state_.seek(layerAt(pressed_.row), along(at.x(), track.x(), track.width())); viewport()->update(); return; }
  if (pressed_.part == Part::TransitionTime) { state_.setOwnerProperty(ProjectState::layerPath(layerAt(pressed_.row)), "layer", "transition", std::round(along(at.x() - kTag / 2, track.x(), track.width() - kTag) * kLongest * 10) / 10); return; }
  const double value = 1 - along(at.y() - kTag / 2, track.y(), track.height() - kTag);
  const char* key = pressed_.part == Part::Av ? "av" : pressed_.part == Part::Volume ? "volume" : "opacity";
  state_.setOwnerProperty(ProjectState::layerPath(layerAt(pressed_.row)), "layer", key, value);
}

void ClipGrid::chooseMode(const std::string& layerId, const char* key, bool transitions, const QPoint& at) {
  const json::Value* layer = state_.layer(layerId);
  const QString now = layer ? text(layer->find(key)) : QString();
  BlendBox modes(transitions);
  QMenu menu(this);
  for (int index = 0; index < modes.count(); ++index) {
    QAction* action = menu.addAction(modes.itemText(index));
    action->setCheckable(true);
    action->setChecked(modes.itemData(index).toString() == now);
    action->setData(modes.itemData(index));
  }
  pressed_ = {};
  if (const QAction* chosen = menu.exec(viewport()->mapToGlobal(at))) state_.setLayerValue(layerId, key, chosen->data().toString().toStdString());
}

void ClipGrid::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) return;
  const Hit hit = hitTest(event->position().toPoint());
  pressed_ = hit;
  pressedAt_ = event->position().toPoint();
  const std::string layerId = layerAt(hit.row);
  const QString layer = q(layerId);
  const json::Value* value = state_.layer(layerId);
  const auto toggled = [](const json::Value* owner, const char* key) { return !(owner && flag(owner->find(key))); };
  if (!hit.group.empty()) {
    const json::Value* group = state_.group(hit.group);
    switch (hit.part) {
      case Part::Fold: state_.setGroupValue(hit.group, "collapsed", toggled(group, "collapsed")); rebuild(); break;
      case Part::Name: emit groupSelected(q(hit.group)); break;
      case Part::Eject: emit groupCleared(q(hit.group)); break;
      case Part::Bypass: state_.setGroupValue(hit.group, "bypass", toggled(group, "bypass")); break;
      case Part::Solo: state_.setGroupValue(hit.group, "solo", toggled(group, "solo")); break;
      case Part::GroupColumn: emit groupColumn(q(hit.group), hit.column); break;
      case Part::Opacity: dragFader(pressedAt_); break;
      default: break;
    }
    viewport()->update();
    return;
  }
  switch (hit.part) {
    case Part::MasterEject: emit compositionCleared(); break;
    case Part::MasterBypass: state_.setCompositionValue("bypass", toggled(&state_.project(), "bypass")); break;
    case Part::MasterLevel: case Part::MasterSpeed: case Part::Av: case Part::Volume: case Part::Opacity: case Part::Playhead: case Part::TransitionTime: dragFader(pressedAt_); break;
    case Part::Column: heldColumn_ = hit.column; setActiveColumn(hit.column); emit columnPressed(hit.column); break;
    case Part::Eject: emit layerCleared(layer); break;
    case Part::Bypass: state_.setLayerValue(layerId, "bypass", toggled(value, "bypass")); break;
    case Part::Solo: state_.setLayerValue(layerId, "solo", toggled(value, "solo")); break;
    case Part::BusA: case Part::BusB: {
      const std::string side = hit.part == Part::BusA ? "A" : "B";
      state_.setLayerValue(layerId, "group", value && text(value->find("group")) == q(side) ? json::Value("none") : json::Value(side));
      break;
    }
    case Part::Blend: chooseMode(layerId, "blend", false, partRect(hit.row, Part::Blend).bottomLeft()); break;
    case Part::TransitionMode: chooseMode(layerId, "transitionMode", true, partRect(hit.row, Part::TransitionMode).bottomLeft()); break;
    case Part::Backward: case Part::Pause: case Part::Forward:
      if (const json::Value* clip = playing(hit.row)) {
        const std::string id = text(clip->find("id")).toStdString();
        if (hit.part == Part::Pause) { state_.setClipValue(layerId, id, "paused", toggled(clip, "paused")); break; }
        state_.setClipValue(layerId, id, "direction", hit.part == Part::Forward ? 1 : -1);
        state_.setClipValue(layerId, id, "paused", false);
        state_.setClipValue(layerId, id, "random", false);
      }
      break;
    case Part::Name: emit layerSelected(layer); break;
    case Part::Current: case Part::CurrentName:
      emit layerSelected(layer);
      if (const std::string active = state_.activeClip(layerId); !active.empty()) emit clipSelected(layer, q(active));
      break;
    case Part::SlotName:
      if (event->modifiers() & Qt::ShiftModifier) { emit rangeSelected(layer, hit.column); break; }
      emit layerSelected(layer);
      if (const std::string clip = clipAt(hit.row, hit.column); !clip.empty()) emit clipSelected(layer, q(clip));
      else emit slotSelected(layer, hit.column);
      break;
    case Part::Slot: {
      if (event->modifiers() & Qt::ShiftModifier) { emit rangeSelected(layer, hit.column); break; }
      const json::Value* covered = value ? state_.coveredAt(*value, hit.column) : nullptr;
      if (covered && coveredRect(hit.row, hit.column).contains(pressedAt_)) {
        emit layerSelected(layer);
        emit clipSelected(layer, text(covered->find("id")));
        break;
      }
      const std::string clip = clipAt(hit.row, hit.column);
      if (clip.empty()) { emit layerSelected(layer); emit slotSelected(layer, hit.column); emit layerCleared(layer); break; }
      heldLayer_ = layerId;
      heldClip_ = clip;
      emit clipTriggered(layer, q(clip));
      break;
    }
    default: break;
  }
  viewport()->update();
}

void ClipGrid::mouseMoveEvent(QMouseEvent* event) {
  const QPoint at = event->position().toPoint();
  if (event->buttons() & Qt::LeftButton) {
    switch (pressed_.part) {
      case Part::MasterLevel: case Part::MasterSpeed: case Part::Av: case Part::Volume: case Part::Opacity: case Part::Playhead: case Part::TransitionTime: dragFader(at); return;
      case Part::Slot: case Part::SlotName: {
        // Clips move by dragging them.
        std::string clip = clipAt(pressed_.row, pressed_.column);
        // The small picture of a covered clip drags that one.
        const json::Value* owner = state_.layer(layerAt(pressed_.row));
        if (const json::Value* covered = owner ? state_.coveredAt(*owner, pressed_.column) : nullptr; covered && coveredRect(pressed_.row, pressed_.column).contains(pressedAt_)) clip = text(covered->find("id")).toStdString();
        if (clip.empty() || (at - pressedAt_).manhattanLength() < QApplication::startDragDistance()) return;
        auto* drag = new QDrag(this);
        auto* dragged = new QMimeData;
        dragged->setData(QLatin1String(kClipMime), QByteArray::fromStdString(clip));
        drag->setMimeData(dragged);
        if (const auto found = pictures_.constFind(q(clip)); found != pictures_.constEnd()) drag->setPixmap(found->scaled(kSlot, kArt, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        pressed_ = {};
        drag->exec(Qt::MoveAction | Qt::CopyAction, Qt::MoveAction);
        return;
      }
      default: return;
    }
  }
  const Hit hit = hitTest(at);
  if (hit.part == hover_.part && hit.row == hover_.row && hit.column == hover_.column && hit.group == hover_.group) return;
  hover_ = hit;
  viewport()->setToolTip(help(hit));
  viewport()->update();
}

void ClipGrid::mouseReleaseEvent(QMouseEvent*) {
  pressed_ = {};
  if (!heldClip_.empty()) emit clipReleased(q(std::exchange(heldLayer_, {})), q(std::exchange(heldClip_, {})));
  if (heldColumn_ >= 0) emit columnReleased(std::exchange(heldColumn_, -1));
}

QRect ClipGrid::coveredRect(int row, int column) const { return QRect(partRect(row, Part::Slot, column).topLeft() + QPoint(2, 2), QSize(25, 25)); }

void ClipGrid::mouseDoubleClickEvent(QMouseEvent* event) {
  const Hit hit = hitTest(event->position().toPoint());
  if (event->button() != Qt::LeftButton) return;
  if (hit.part == Part::Name && hit.group.empty() && hit.row >= 0) { emit layerRename(q(layerAt(hit.row))); return; }
  // Back to the middle: a fader at full, the speed at 1.
  if (hit.part == Part::MasterSpeed) { state_.setOwnerProperty("", "composition", "speed", 1.0); return; }
  if (hit.part == Part::MasterLevel) { state_.setOwnerProperty("", "composition", "av", 1.0); return; }
  if (hit.row >= 0 && (hit.part == Part::Av || hit.part == Part::Volume || hit.part == Part::Opacity)) {
    state_.setOwnerProperty(ProjectState::layerPath(layerAt(hit.row)), "layer", hit.part == Part::Av ? "av" : hit.part == Part::Volume ? "volume" : "opacity", 1.0);
    return;
  }
  if (hit.part == Part::Slot && clipAt(hit.row, hit.column).empty()) { emit sourceRequested(q(layerAt(hit.row)), hit.column); return; }
  mousePressEvent(event);
}

bool ClipGrid::viewportEvent(QEvent* event) {
  if (event->type() == QEvent::Leave) { hover_ = {}; viewport()->update(); }
  return QAbstractScrollArea::viewportEvent(event);
}

QString ClipGrid::help(const Hit& hit) const {
  if (!hit.group.empty()) {
    switch (hit.part) {
      case Part::Fold: return tr("Shows or hides the layers of this group.");
      case Part::Name: return tr("Selects this group.");
      case Part::Eject: return tr("Clears every layer of this group.");
      case Part::Bypass: return tr("Leaves this group out of the output.");
      case Part::Solo: return tr("Shows only this group.");
      case Part::Opacity: return tr("The opacity of this group.");
      case Part::GroupColumn: return tr("Triggers column %1 in this group.").arg(hit.column + 1);
      default: return {};
    }
  }
  switch (hit.part) {
    case Part::Eject: return tr("Clears this layer.");
    case Part::Bypass: return tr("Leaves this layer out of the output.");
    case Part::Solo: return tr("Shows only this layer.");
    case Part::Blend: return tr("How this layer mixes with the layers below it.");
    case Part::Name: return tr("Selects this layer. Right-click for more.");
    case Part::Av: return tr("Master: sound and picture of this layer together.");
    case Part::Volume: return tr("The volume of this layer.");
    case Part::Opacity: return tr("The opacity of this layer.");
    case Part::BusA: case Part::BusB: return tr("Assigns this layer to a bus of the crossfader.");
    case Part::Current: case Part::CurrentName: return tr("The clip that plays in this layer.");
    case Part::Backward: return tr("Plays this layer's clip backwards.");
    case Part::Pause: return tr("Pauses this layer's clip.");
    case Part::Forward: return tr("Plays this layer's clip forwards.");
    case Part::Playhead: return tr("Where this layer's clip is. Drag to move it.");
    case Part::TransitionTime: { const json::Value* layer = state_.layer(layerAt(hit.row)); return tr("How long this layer takes to change clips: %1 s.").arg(num(layer ? layer->find("transition") : nullptr, 0), 0, 'f', 1); }
    case Part::TransitionMode: return tr("How this layer changes from one clip to the next.");
    case Part::Slot: return clipAt(hit.row, hit.column).empty() ? tr("An empty clip slot. Drop a file or a source here, or double-click.") : tr("%1. Click to trigger it.").arg(clipName(hit.row, hit.column));
    case Part::SlotName: return clipAt(hit.row, hit.column).empty() ? QString() : tr("%1. Click its name to select it without triggering.").arg(clipName(hit.row, hit.column));
    case Part::Column: return tr("Triggers every clip of column %1. Right-click for more.").arg(hit.column + 1);
    case Part::MasterEject: return tr("Clears every layer.");
    case Part::MasterBypass: return tr("Bypasses the effects of the composition.");
    case Part::MasterLevel: return tr("Master: sound and picture of the composition together.");
    case Part::MasterSpeed: return tr("The speed of the composition. Double-click for 1.");
    default: return {};
  }
}

// ---------------------------------------------------------------- menus

void ClipGrid::contextMenuEvent(QContextMenuEvent* event) {
  const Hit hit = hitTest(viewport()->mapFromGlobal(event->globalPos()));
  if (hit.part == Part::Column) { emit columnMenu(hit.column, event->globalPos()); return; }
  QMenu* menu = nullptr;
  if (!hit.group.empty()) {
    menu = new QMenu(this);
    menu->addAction(tr("Ungroup"), this, [this, id = q(hit.group)] { emit groupDissolve(id); });
  } else if (hit.part == Part::Slot || hit.part == Part::SlotName) menu = cellMenu(hit.row, hit.column);
  else if (hit.row >= 0) menu = layerMenu(hit.row);
  if (!menu) return;
  menu->exec(event->globalPos());
  menu->deleteLater();
}

QMenu* ClipGrid::layerMenu(int row) {
  auto* menu = new QMenu(this);
  menu->setObjectName(QStringLiteral("layerMenu"));
  const QString layerId = q(layerAt(row));
  const int index = state_.layerIndex(layerId.toStdString());  // rows are top-down
  const int count = static_cast<int>(state_.layersTopDown().size());
  menu->addAction(tr("Rename…"), this, [this, layerId] { emit layerRename(layerId); })->setObjectName(QStringLiteral("rename"));
  menu->addSeparator();
  menu->addAction(tr("Add layer above"), this, [this, index] { emit layerAdd(index + 1); })->setObjectName(QStringLiteral("addAbove"));
  menu->addAction(tr("Add layer below"), this, [this, index] { emit layerAdd(index); })->setObjectName(QStringLiteral("addBelow"));
  menu->addAction(tr("Duplicate"), this, [this, layerId] { emit layerDuplicate(layerId); })->setObjectName(QStringLiteral("duplicate"));
  menu->addSeparator();
  QAction* up = menu->addAction(tr("Move up"), this, [this, layerId, index] { emit layerMove(layerId, index + 1); });
  up->setObjectName(QStringLiteral("moveUp"));
  up->setEnabled(index >= 0 && index + 1 < count);
  QAction* down = menu->addAction(tr("Move down"), this, [this, layerId, index] { emit layerMove(layerId, index - 1); });
  down->setObjectName(QStringLiteral("moveDown"));
  down->setEnabled(index > 0);
  menu->addSeparator();
  // Groups: a new one, the one of the layer above, or out of the current one.
  const QString group = q(state_.groupOf(layerId.toStdString()));
  menu->addAction(tr("New group"), this, [this, layerId] { emit groupCreate(layerId); })->setObjectName(QStringLiteral("groupCreate"));
  const QString above = row > 0 ? q(state_.groupOf(layerAt(row - 1))) : QString();
  QAction* join = menu->addAction(tr("Join the group above"), this, [this, layerId, above] { emit groupJoin(layerId, above); });
  join->setObjectName(QStringLiteral("groupJoin"));
  join->setEnabled(!above.isEmpty() && above != group);
  QAction* leave = menu->addAction(tr("Leave group"), this, [this, layerId] { emit groupLeave(layerId); });
  leave->setObjectName(QStringLiteral("groupLeave"));
  leave->setEnabled(!group.isEmpty());
  QAction* dissolve = menu->addAction(tr("Ungroup"), this, [this, group] { emit groupDissolve(group); });
  dissolve->setObjectName(QStringLiteral("groupDissolve"));
  dissolve->setEnabled(!group.isEmpty());
  menu->addSeparator();
  QAction* remove = menu->addAction(tr("Remove layer"), this, [this, layerId] { emit layerRemove(layerId); });
  remove->setObjectName(QStringLiteral("remove"));
  remove->setEnabled(count > 1);
  return menu;
}

QMenu* ClipGrid::cellMenu(int row, int column) {
  auto* menu = new QMenu(this);
  menu->setObjectName(QStringLiteral("cellMenu"));
  const QString layerId = q(layerAt(row));
  const bool filled = !clipAt(row, column).empty();
  menu->addAction(filled ? tr("Replace with source…") : tr("Add source…"), this, [this, layerId, column] { emit sourceRequested(layerId, column); })
      ->setObjectName(QStringLiteral("addSource"));
  if (!filled) {
    menu->addAction(tr("Import media…"), this, [this, layerId, column] { emit importRequested(layerId, column, false); })->setObjectName(QStringLiteral("importMedia"));
    menu->addAction(tr("Import image sequence…"), this, [this, layerId, column] { emit importRequested(layerId, column, true); })->setObjectName(QStringLiteral("importSequence"));
    menu->addSeparator();
    auto& registry = logic::Registry::instance();
    for (const char* source : {"solid", "gradient", "text-animator"})
      if (const json::Value* definition = registry.definition(logic::Registry::Kind::Source, source))
        menu->addAction(tr("Add %1").arg(text(definition->find("name"))), this, [this, layerId, column, source] { emit sourceDropped(layerId, column, QLatin1String(source)); })->setObjectName(QStringLiteral("quick:") + QLatin1String(source));
    menu->addAction(tr("Add effect clip"), this, [this, layerId, column] { emit effectClipRequested(layerId, column); })->setObjectName(QStringLiteral("effectClip"));
    menu->addSeparator();
  }
  if (const json::Value* clip = clipIn(row, column))
    if (const QString path = text(clip->find("path")); !path.isEmpty()) menu->addAction(tr("Show in folder"), this, [this, path] { emit revealRequested(path); })->setObjectName(QStringLiteral("reveal"));
  QAction* remove = menu->addAction(tr("Remove clip"), this, [this, layerId, column] { emit clipRemove(layerId, column); });
  remove->setObjectName(QStringLiteral("removeClip"));
  remove->setEnabled(filled);
  return menu;
}

// ---------------------------------------------------------------- drops

void ClipGrid::dragEnterEvent(QDragEnterEvent* event) {
  const QMimeData* mime = event->mimeData();
  if (mime->hasFormat(QLatin1String(kEffectMime)) || mime->hasFormat(QLatin1String(kSourceMime)) || mime->hasFormat(QLatin1String(kClipMime)) || mime->hasUrls()) event->acceptProposedAction();
}

void ClipGrid::dragMoveEvent(QDragMoveEvent* event) {
  Hit hit = hitTest(event->position().toPoint());
  const bool slot = hit.part == Part::Slot || hit.part == Part::SlotName, effect = event->mimeData()->hasFormat(QLatin1String(kEffectMime));
  // Everything goes into slots; effects also onto a layer's strip.
  const bool fits = hit.group.empty() && hit.row >= 0 && (slot || (effect && hit.part != Part::None));
  if (!fits) hit = {};
  drop_ = hit;
  viewport()->update();
  if (!fits) { event->ignore(); return; }
  if (event->mimeData()->hasFormat(QLatin1String(kClipMime))) event->setDropAction(event->modifiers() & Qt::ControlModifier ? Qt::CopyAction : Qt::MoveAction);
  event->accept();
}

void ClipGrid::dragLeaveEvent(QDragLeaveEvent*) { drop_ = {}; viewport()->update(); }

void ClipGrid::dropEvent(QDropEvent* event) {
  const Hit hit = drop_;
  drop_ = {};
  viewport()->update();
  if (hit.row < 0) return;
  const QMimeData* mime = event->mimeData();
  const QString layer = q(layerAt(hit.row)), clip = q(clipAt(hit.row, hit.column));
  if (mime->hasFormat(QLatin1String(kEffectMime))) {
    const QString what = QString::fromUtf8(mime->data(QLatin1String(kEffectMime)));
    // On an empty slot it makes an effect clip.
    emit effectDropped(layer, hit.column, clip, what.section(QLatin1Char(':'), 1), what.startsWith(QLatin1String("audio:")));
  } else if (mime->hasFormat(QLatin1String(kSourceMime))) emit sourceDropped(layer, hit.column, QString::fromUtf8(mime->data(QLatin1String(kSourceMime))));
  else if (mime->hasFormat(QLatin1String(kClipMime))) emit clipDropped(layer, hit.column, QString::fromUtf8(mime->data(QLatin1String(kClipMime))), event->modifiers() & Qt::ControlModifier);
  else if (mime->hasUrls()) {
    QStringList paths;
    for (const QUrl& url : mime->urls()) if (url.isLocalFile()) paths << url.toLocalFile();
    if (!paths.isEmpty()) emit filesDropped(layer, hit.column, paths);
  }
  event->acceptProposedAction();
}

}  // namespace prism::ui
