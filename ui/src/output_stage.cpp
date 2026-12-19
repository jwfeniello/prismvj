#include "output_stage.h"

#include <QKeyEvent>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <numbers>

#include "output/geometry.h"
#include "output/geometry_json.h"
#include "output/output_model.h"
#include "output_editor.h"
#include "output_json.h"

namespace prism::ui {

namespace {
using namespace outputjson;
using json::Value;

constexpr double kPi = std::numbers::pi;
constexpr int kSigns[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
constexpr double kPad = 28;  // room for the rotate handle

QPointF rotated(const QPointF& p, double a) { return {p.x() * std::cos(a) - p.y() * std::sin(a), p.x() * std::sin(a) + p.y() * std::cos(a)}; }
double round4(double v) { return std::round(v * 1e4) / 1e4; }
std::vector<output::Point> plain(const std::vector<QPointF>& list) {
  std::vector<output::Point> out;
  for (const QPointF& p : list) out.push_back({p.x(), p.y()});
  return out;
}
std::vector<QPointF> widget(const std::vector<output::Point>& list) {
  std::vector<QPointF> out;
  for (const output::Point& p : list) out.push_back({p.x, p.y});
  return out;
}
QPointF corner(const OutputStage::Frame& f, int k, double dx = 1, double dy = 1) {
  return QPointF(f.cx, f.cy) + rotated({kSigns[k][0] * dx * f.w / 2, kSigns[k][1] * dy * f.h / 2}, f.rot);
}
std::vector<QPointF> flat(const Value* path, const QString& mode, int segments) {
  return path ? widget(output::flattenPath(output::fromjson::pathPoints(*path), mode.toStdString(), segments)) : std::vector<QPointF>();
}

// Maps frame `from` onto frame `to`: scale in from's rotated axes, then to's rotation.
struct Affine {
  OutputStage::Frame from, to;
  QPointF linear(const QPointF& v) const {
    const double sx = from.w > 1e-9 ? to.w / from.w : 1, sy = from.h > 1e-9 ? to.h / from.h : 1;
    const QPointF a = rotated(v, -from.rot);
    return rotated({a.x() * sx, a.y() * sy}, to.rot);
  }
  QPointF map(const QPointF& p) const { return QPointF(to.cx, to.cy) + linear(p - QPointF(from.cx, from.cy)); }
};
}  // namespace

OutputStage::OutputStage(OutputEditor* editor) : QWidget(editor), editor_(editor) {
  setObjectName(QStringLiteral("outputStage"));
  setMinimumSize(320, 220);
  setMouseTracking(true);
  setFocusPolicy(Qt::StrongFocus);
}

// ---- Geometry

bool OutputStage::input() const { return editor_->tab() == QLatin1String("input"); }

QSizeF OutputStage::content() const {
  if (input()) return {double(editor_->compositionWidth()), double(editor_->compositionHeight())};
  const Value ctx = editor_->screenContext(editor_->selection().screen);
  return {num(ctx.find("screenWidth"), 1920), num(ctx.find("screenHeight"), 1080)};
}

OutputStage::View OutputStage::view() const {
  const QSizeF size = content();
  const double scale = std::max(0.01, std::min((width() - kPad * 2) / size.width(), (height() - kPad * 2) / size.height())) * zoom_;
  return {scale, (width() - size.width() * scale) / 2 + pan_.x(), (height() - size.height() * scale) / 2 + pan_.y()};
}

QPointF OutputStage::toWidget(const QPointF& p) const {
  const View v = view();
  return {v.ox + p.x() * v.scale, v.oy + p.y() * v.scale};
}

QPointF OutputStage::toContent(const QPointF& at) const {
  const View v = view();
  return {(at.x() - v.ox) / v.scale, (at.y() - v.oy) / v.scale};
}

void OutputStage::resetView() {
  zoom_ = 1;
  pan_ = {};
  update();
}

void OutputStage::clearActivePoint() {
  activeKind_.clear();
  activePart_.clear();
  activeIndex_ = -1;
  update();
}

std::vector<QPointF> OutputStage::outline(const QString& kind, int index) const {
  const Value* item = editor_->itemValue({kind, index});
  if (!item) return {};
  if (kind == QLatin1String("mask")) return flat(item->find("points"), str(item->find("mode")), 12);
  const output::Slice parsed = output::fromjson::slice(*item);
  return widget(input() ? output::sliceInputOutline(parsed) : output::sliceOutputOutline(parsed, 8));
}

std::vector<OutputItem> OutputStage::transformable() const {
  std::vector<OutputItem> out;
  for (const OutputItem& item : editor_->selectedItems())
    if (!input() || item.kind == QLatin1String("slice")) out.push_back(item);
  return out;
}

// Hit testing order: masks over slices, the first of a list in front.
std::vector<OutputItem> OutputStage::itemsFrontFirst() const {
  std::vector<OutputItem> out;
  Value* screen = editor_->screenValue(editor_->selection().screen);
  if (!screen) return out;
  if (!input()) for (int i = 0; i < count(screen->find("masks")); ++i) out.push_back({QStringLiteral("mask"), i});
  for (int i = 0; i < count(screen->find("slices")); ++i) out.push_back({QStringLiteral("slice"), i});
  return out;
}

// The rotated input rectangle of a regular slice, else the bounding box.
OutputStage::Frame OutputStage::frameOf(const OutputItem& item) const {
  const Value* value = editor_->itemValue(item);
  if (input() && value && item.kind == QLatin1String("slice") && str(value->find("type")) != QLatin1String("polygon")) {
    const Value* in = value->find("input");
    const Value* r = in->find("rect");
    const double w = num(r->find("width")), h = num(r->find("height"));
    return {num(r->find("x")) + w / 2, num(r->find("y")) + h / 2, w, h, num(in->find("rotation")) * kPi / 180};
  }
  const output::Rect b = output::polygonBounds(plain(outline(item.kind, item.index)));
  return {b.x + b.width / 2, b.y + b.height / 2, b.width, b.height, 0};
}

QString OutputStage::keyOf(const std::vector<OutputItem>& items) const {
  QStringList ids;
  for (const OutputItem& item : items) if (const Value* value = editor_->itemValue(item)) ids << str(value->find("id"));
  ids.sort();
  return editor_->tab() + QLatin1Char('|') + QString::number(editor_->selection().screen) + QLatin1Char('|') + ids.join(QLatin1Char(','));
}

// The shared bounding box, aligned to the angle the group was turned to.
OutputStage::Frame OutputStage::groupFrame(const std::vector<OutputItem>& items) const {
  const double rot = (groupKey_ == keyOf(items) ? groupDegrees_ : 0) * kPi / 180;
  std::vector<output::Point> all;
  for (const OutputItem& item : items)
    for (const QPointF& p : outline(item.kind, item.index)) {
      const QPointF q = rotated(p, -rot);
      all.push_back({q.x(), q.y()});
    }
  const output::Rect b = output::polygonBounds(all);
  const QPointF c = rotated({b.x + b.width / 2, b.y + b.height / 2}, rot);
  return {c.x(), c.y(), b.width, b.height, rot};
}

std::optional<OutputStage::Frame> OutputStage::selectionFrame() const {
  const auto items = transformable();
  if (items.empty()) return std::nullopt;
  return editor_->selectedItems().size() > 1 ? groupFrame(items) : frameOf(items.front());
}

// ---- Transforms

// The point lists a transform moves on this tab. Slice masks travel with
// their slice on the Input Selection stage.
std::vector<Value*> OutputStage::pointSets(const OutputItem& item, Value* value) const {
  if (item.kind == QLatin1String("mask")) return {member(value, "points")};
  const bool polygon = str(value->find("type")) == QLatin1String("polygon");
  if (!input()) return {member(member(value, "output"), polygon ? "points" : "corners")};
  std::vector<Value*> out;
  if (polygon) out.push_back(member(member(value, "input"), "points"));
  Value* mask = member(value, "mask");
  if (mask && flag(mask->find("enabled"))) out.push_back(member(mask, "points"));
  return out;
}

void OutputStage::applyAffine(const OutputItem& item, const Value& snapshot, const Frame& from, const Frame& to, bool group) {
  Value* live = editor_->itemValue(item);
  if (!live) return;
  const Affine affine{from, to};
  Value before = fresh(snapshot);
  const auto sets = pointSets(item, live), old = pointSets(item, &before);
  for (std::size_t s = 0; s < sets.size() && s < old.size(); ++s)
    for (int i = 0; i < count(sets[s]) && i < count(old[s]); ++i) {
      Value* p = element(sets[s], i);
      const Value* source = element(old[s], i);
      const QPointF q = affine.map(pointOf(*source));
      setPoint(p, q.x(), q.y());
      for (const char* key : {"in", "out"})
        if (const Value* handle = source->find(key); handle && handle->isObject()) set(p, key, pointValue(affine.linear(pointOf(*handle))));
    }
  if (item.kind != QLatin1String("slice")) return;
  Value* in = member(live, "input");
  if (str(live->find("type")) == QLatin1String("polygon")) {
    set(in, "rect", fresh(output::boundsOf(*in->find("points"))));
    Value* out = member(live, "output");
    set(out, "corners", fresh(output::rectCorners(output::boundsOf(*out->find("points")))));
    return;
  }
  if (!input()) return;
  double cx = to.cx, cy = to.cy, w = std::max(1.0, to.w), h = std::max(1.0, to.h), degrees = to.rot * 180 / kPi;
  if (group) {
    // The slice's own rectangle and rotation, from its mapped axes.
    const Value* r = before.find("input")->find("rect");
    const double rw = num(r->find("width")), rh = num(r->find("height")), own = num(before.find("input")->find("rotation")), rot = own * kPi / 180;
    const QPointF c = affine.map({num(r->find("x")) + rw / 2, num(r->find("y")) + rh / 2});
    const QPointF ex = affine.linear(rotated({rw, 0}, rot)), ey = affine.linear(rotated({0, rh}, rot));
    cx = c.x();
    cy = c.y();
    w = std::max(1.0, std::hypot(ex.x(), ex.y()));
    h = std::max(1.0, std::hypot(ey.x(), ey.y()));
    double turn = (std::atan2(ex.y(), ex.x()) - rot) * 180 / kPi;
    turn -= std::round(turn / 360) * 360;
    degrees = own + turn;
  }
  set(in, "rect", json::Object{{"x", cx - w / 2}, {"y", cy - h / 2}, {"width", w}, {"height", h}});
  set(in, "rotation", round4(degrees) + 0.0);
}

void OutputStage::transformTo(const Frame& to) {
  current_ = to;
  const bool group = editor_->selectedItems().size() > 1;
  for (const Member& m : members_) applyAffine(m.item, m.snapshot, frame_, to, group);
  if (!group) return;
  std::vector<OutputItem> items;
  for (const Member& m : members_) items.push_back(m.item);
  groupKey_ = keyOf(items);
  const double degrees = to.rot * 180 / kPi;
  groupDegrees_ = round4(degrees - 360 * std::floor((degrees + 180) / 360));
}

void OutputStage::rotateSelection(double degrees) {
  const auto frame = selectionFrame();
  if (!frame) return;
  editor_->checkpoint();
  frame_ = *frame;
  members_.clear();
  for (const OutputItem& item : transformable()) members_.push_back({item, fresh(*editor_->itemValue(item)), {}});
  Frame to = *frame;
  to.rot = degrees * kPi / 180;
  transformTo(to);
  current_.reset();
  members_.clear();
  editor_->changed(false);
}

void OutputStage::snapTargets(const std::vector<OutputItem>& exclude, std::vector<double>* xs, std::vector<double>* ys) const {
  const QSizeF size = content();
  *xs = {0, size.width() / 2, size.width()};
  *ys = {0, size.height() / 2, size.height()};
  for (const OutputItem& item : itemsFrontFirst()) {
    if (std::find(exclude.begin(), exclude.end(), item) != exclude.end()) continue;
    const output::Rect b = output::polygonBounds(plain(outline(item.kind, item.index)));
    for (double x : {b.x, b.x + b.width / 2, b.x + b.width}) xs->push_back(x);
    for (double y : {b.y, b.y + b.height / 2, b.y + b.height}) ys->push_back(y);
  }
}

// ---- Handles

std::vector<OutputStage::Handle> OutputStage::pointHandles() const {
  std::vector<Handle> out;
  const auto selected = editor_->selectedItems();
  if (selected.size() != 1) return out;
  const OutputItem item = selected.front();
  Value* value = editor_->itemValue(item);
  if (!value) return out;
  const auto path = [&](const Value* list, const QString& kind, bool bezier) {
    for (int i = 0; i < count(list); ++i) {
      const Value& p = list->asArray()[static_cast<std::size_t>(i)];
      const QPointF at = pointOf(p);
      out.push_back({kind, i, at});
      if (!bezier) continue;
      for (const char* part : {"in", "out"}) {
        const Value* handle = p.find(part);
        out.push_back({kind, i, at + (handle && handle->isObject() ? pointOf(*handle) : QPointF()), QString::fromLatin1(part), at});
      }
    }
  };
  if (item.kind == QLatin1String("mask")) {
    if (!input()) path(value->find("points"), QStringLiteral("mask"), str(value->find("mode")) == QLatin1String("bezier"));
    return out;
  }
  const bool polygon = str(value->find("type")) == QLatin1String("polygon");
  if (input()) {
    const Value* mask = value->find("mask");
    if (polygon) path(value->find("input")->find("points"), QStringLiteral("ipoly"), false);
    else if (mask && flag(mask->find("enabled"))) path(mask->find("points"), QStringLiteral("smask"), str(mask->find("mode")) == QLatin1String("bezier"));
    return out;
  }
  const Value* outValue = value->find("output");
  if (polygon) { path(outValue->find("points"), QStringLiteral("opoly"), false); return out; }
  path(outValue->find("corners"), QStringLiteral("corner"), false);
  const Value* warp = outValue->find("warp");
  const QString mode = str(warp->find("mode"));
  const auto h = output::quadHomography(points(outValue->find("corners")));
  if (!h || (mode != QLatin1String("grid") && mode != QLatin1String("bezier"))) return out;
  const auto onScreen = [&](double x, double y) { const output::Point q = output::applyHomography(*h, x, y); return QPointF(q.x, q.y); };
  const Value* list = warp->find("points");
  for (int i = 0; i < count(list); ++i) {
    const QPointF p = pointOf(list->asArray()[static_cast<std::size_t>(i)]);
    out.push_back({QStringLiteral("warp"), i, onScreen(p.x(), p.y())});
  }
  // Bezier grids: tangent handles on the active grid point, at point ± tangent along each axis.
  if (mode == QLatin1String("bezier") && activeKind_ == QLatin1String("warp") && activeIndex_ >= 0 && activeIndex_ < count(list))
    if (const auto parsed = output::fromjson::warp(warp)) {
      const output::Tangents tangents = output::warpTangents(*parsed);
      const auto i = static_cast<std::size_t>(activeIndex_);
      const QPointF p = pointOf(list->asArray()[i]);
      for (const auto& [part, t, sign] : {std::tuple{"hu+", tangents.hu[i], 1.0}, {"hu-", tangents.hu[i], -1.0}, {"hv+", tangents.hv[i], 1.0}, {"hv-", tangents.hv[i], -1.0}})
        out.push_back({QStringLiteral("warp"), activeIndex_, onScreen(p.x() + sign * t.x, p.y() + sign * t.y), QString::fromLatin1(part), onScreen(p.x(), p.y())});
    }
  return out;
}

std::vector<OutputStage::Handle> OutputStage::handles() const {
  if (editor_->mode() == QLatin1String("points")) return pointHandles();
  std::vector<Handle> out;
  const auto frame = selectionFrame();
  if (!frame) return out;
  for (int k = 0; k < 4; ++k) out.push_back({QStringLiteral("scale"), k, corner(*frame, k)});
  const QPointF top = QPointF(frame->cx, frame->cy) + rotated({0, -frame->h / 2}, frame->rot);
  out.push_back({QStringLiteral("rotate"), 0, top + rotated({0, -26 / view().scale}, frame->rot), {}, top});
  return out;
}

// The handle drawn last is on top (warp points over the corner pins they start on).
std::optional<OutputStage::Handle> OutputStage::hitHandle(const QPointF& at) const {
  const auto all = handles();
  for (auto it = all.rbegin(); it != all.rend(); ++it)
    if (QLineF(toWidget(it->at), at).length() <= (it->kind == QLatin1String("corner") ? 11 : 8)) return *it;
  return std::nullopt;
}

std::optional<OutputItem> OutputStage::hitItem(const QPointF& at) const {
  for (const OutputItem& item : itemsFrontFirst()) {
    const auto polygon = plain(outline(item.kind, item.index));
    if (polygon.size() >= 3 && output::pointInPolygon({at.x(), at.y()}, polygon)) return item;
  }
  return std::nullopt;
}

Value* OutputStage::pathFor(const QString& kind) const {
  Value* item = editor_->selectedItem();
  if (!item) return nullptr;
  if (kind == QLatin1String("mask")) return member(item, "points");
  if (kind == QLatin1String("smask")) return member(member(item, "mask"), "points");
  if (kind == QLatin1String("ipoly")) return member(member(item, "input"), "points");
  if (kind == QLatin1String("opoly")) return member(member(item, "output"), "points");
  if (kind == QLatin1String("corner")) return member(member(item, "output"), "corners");
  return nullptr;
}

namespace {
// A polygon slice keeps its input rectangle and output corners at the bounds of its points.
void syncPolygon(Value* item) {
  if (!item || str(item->find("type")) != QLatin1String("polygon")) return;
  Value* in = member(item, "input");
  Value* out = member(item, "output");
  set(in, "rect", fresh(output::boundsOf(*in->find("points"))));
  set(out, "corners", fresh(output::rectCorners(output::boundsOf(*out->find("points")))));
}
}  // namespace

void OutputStage::setHandle(const Handle& handle, const QPointF& to, bool mirror) {
  Value* item = editor_->selectedItem();
  if (!item) return;
  if (handle.kind == QLatin1String("warp")) {
    Value* out = member(item, "output");
    const auto h = output::quadHomography(points(out->find("corners")));
    const auto inverse = h ? output::invertHomography(*h) : std::nullopt;
    Value* point = element(member(member(out, "warp"), "points"), handle.index);
    if (!inverse || !point) return;
    const output::Point q = output::applyHomography(*inverse, to.x(), to.y());
    if (handle.part.isEmpty()) { setPoint(point, std::clamp(q.x, -4.0, 5.0), std::clamp(q.y, -4.0, 5.0)); return; }
    // One tangent per axis: either end sets it and the other end mirrors.
    const double sign = handle.part.endsWith(QLatin1Char('-')) ? -1 : 1;
    const QPointF old = pointOf(*point);
    set(point, handle.part.left(2).toStdString(), pointValue({std::clamp(sign * (q.x - old.x()), -4.0, 4.0), std::clamp(sign * (q.y - old.y()), -4.0, 4.0)}));
    return;
  }
  Value* point = element(pathFor(handle.kind), handle.index);
  if (!point) return;
  if (handle.part.isEmpty()) setPoint(point, to.x(), to.y());
  else {
    const QPointF offset = to - pointOf(*point);
    set(point, handle.part.toStdString(), pointValue(offset));
    if (mirror) set(point, handle.part == QLatin1String("in") ? "out" : "in", pointValue(-offset));
  }
  if (handle.kind == QLatin1String("ipoly") || handle.kind == QLatin1String("opoly")) syncPolygon(item);
}

bool OutputStage::insertPoint(const QString& kind, const QPointF& at, double threshold) {
  Value* list = pathFor(kind);
  const int n = count(list);
  if (!n || n >= kMaxPoints) return false;
  int best = -1;
  double bestT = 0, bestDistance = threshold;
  for (int i = 0; i < n; ++i) {
    const QPointF a = pointOf(*element(list, i)), b = pointOf(*element(list, (i + 1) % n)), d = b - a;
    const double length = QPointF::dotProduct(d, d), t = std::clamp(QPointF::dotProduct(at - a, d) / (length > 0 ? length : 1), 0.0, 1.0);
    const double distance = QLineF(at, a + t * d).length();
    if (distance <= bestDistance) { best = i; bestT = t; bestDistance = distance; }
  }
  if (best < 0) return false;
  editor_->checkpoint();
  const auto insert = [&](Value* points) {
    const QPointF a = pointOf(*element(points, best)), b = pointOf(*element(points, (best + 1) % count(points)));
    json::Array* array = json::mutableArray(*points);
    array->insert(array->begin() + best + 1, pointValue(a + bestT * (b - a)));
  };
  if (kind == QLatin1String("ipoly") || kind == QLatin1String("opoly")) {
    // Input and output points of a polygon slice stay paired.
    insert(pathFor(QStringLiteral("ipoly")));
    insert(pathFor(QStringLiteral("opoly")));
    syncPolygon(editor_->selectedItem());
  } else insert(list);
  return true;
}

bool OutputStage::removePoint(const Handle& handle) {
  Value* list = pathFor(handle.kind);
  if (!handle.part.isEmpty() || handle.kind == QLatin1String("corner") || count(list) <= 3 || handle.index >= count(list)) return false;
  editor_->checkpoint();
  const auto erase = [&](Value* points) { json::Array* array = json::mutableArray(*points); array->erase(array->begin() + handle.index); };
  if (handle.kind == QLatin1String("ipoly") || handle.kind == QLatin1String("opoly")) {
    erase(pathFor(QStringLiteral("ipoly")));
    erase(pathFor(QStringLiteral("opoly")));
    syncPolygon(editor_->selectedItem());
  } else erase(list);
  clearActivePoint();
  return true;
}

// ---- Drawing shapes

void OutputStage::startDrawing() {
  drawing_.emplace();
  editor_->setHint(input() ? tr("Click to place polygon points. Click the first point or double-click to finish.")
                           : tr("Click to place mask points. Click the first point or double-click to finish."));
  setFocus();
  update();
}

void OutputStage::cancelDrawing() {
  drawing_.reset();
  editor_->setHint({});
  update();
}

void OutputStage::finishDrawing() {
  if (!drawing_) return;
  const std::vector<QPointF> shape = std::move(*drawing_);
  cancelDrawing();
  if (shape.size() < 3) return;
  if (!output::isSimplePolygon(plain(shape))) { editor_->setHint(tr("That shape crosses itself and cannot be used.")); return; }
  json::Array list;
  for (const QPointF& p : shape) list.push_back(pointValue(p));
  if (input()) editor_->addPolygon(list);
  else editor_->addMask(QStringLiteral("rect"), list);
}

// ---- Mouse

void OutputStage::mousePressEvent(QMouseEvent* event) {
  setFocus();
  pressAt_ = event->position();
  const QPointF at = toContent(pressAt_);
  moved_ = false;
  current_.reset();
  members_.clear();
  if (event->button() == Qt::MiddleButton || (space_ && event->button() == Qt::LeftButton)) {
    drag_ = Drag::Pan;
    panStart_ = pan_;
    return;
  }
  if (event->button() != Qt::LeftButton) return;
  if (drawing_) {
    if (drawing_->size() >= 3 && QLineF(toWidget(drawing_->front()), pressAt_).length() <= 10) finishDrawing();
    else if (static_cast<int>(drawing_->size()) < kMaxPoints) drawing_->push_back(at);
    update();
    return;
  }
  start_ = end_ = at;
  const auto take = [this] {
    for (const OutputItem& item : transformable()) members_.push_back({item, fresh(*editor_->itemValue(item)), frameOf(item)});
  };
  if (const auto hit = hitHandle(pressAt_)) {
    handle_ = *hit;
    if (hit->kind == QLatin1String("scale") || hit->kind == QLatin1String("rotate")) {
      drag_ = hit->kind == QLatin1String("scale") ? Drag::Scale : Drag::Rotate;
      frame_ = *selectionFrame();
      take();
    } else {
      drag_ = Drag::Point;
      activeKind_ = hit->kind;
      activeIndex_ = hit->index;
      activePart_ = hit->part;
      mirror_ = !event->modifiers().testFlag(Qt::AltModifier);
    }
    update();
    return;
  }
  const bool shift = event->modifiers().testFlag(Qt::ShiftModifier);
  if (const auto item = hitItem(at)) {
    const auto selected = editor_->selectedItems();
    const bool already = std::find(selected.begin(), selected.end(), *item) != selected.end();
    if (shift) {
      editor_->toggleItem(*item);
      if (already) return;
    } else if (!already) editor_->selectItems({*item});
    take();
    drag_ = Drag::Move;
    return;
  }
  if (!shift && !editor_->selectedItems().empty()) editor_->selectItems({});
  drag_ = Drag::Marquee;
  additive_ = shift;
}

void OutputStage::mouseMoveEvent(QMouseEvent* event) {
  if (drag_ == Drag::None) return;
  const QPointF at = toContent(event->position());
  const Qt::KeyboardModifiers keys = event->modifiers();
  const bool shift = keys.testFlag(Qt::ShiftModifier), snap = editor_->snapping() && !keys.testFlag(Qt::ControlModifier);
  if (drag_ == Drag::Pan) { pan_ = panStart_ + event->position() - pressAt_; update(); return; }
  if (drag_ == Drag::Marquee) { end_ = at; update(); return; }
  if (!moved_) {
    if (QLineF(event->position(), pressAt_).length() < 2) return;
    moved_ = true;
    editor_->checkpoint();
  }
  const double threshold = 8 / view().scale;
  if (drag_ == Drag::Move) {
    QPointF delta = at - start_;
    if (shift) { if (std::abs(delta.x()) > std::abs(delta.y())) delta.setY(0); else delta.setX(0); }
    if (snap) {
      std::vector<OutputItem> own;
      for (const Member& m : members_) own.push_back(m.item);
      std::vector<double> xs, ys, edgesX, edgesY;
      snapTargets(own, &xs, &ys);
      for (const Member& m : members_) {
        std::vector<output::Point> corners;
        for (int k = 0; k < 4; ++k) { const QPointF c = corner(m.frame, k); corners.push_back({c.x(), c.y()}); }
        const output::Rect b = output::polygonBounds(corners);
        for (double x : {b.x, b.x + b.width / 2, b.x + b.width}) edgesX.push_back(x);
        for (double y : {b.y, b.y + b.height / 2, b.y + b.height}) edgesY.push_back(y);
      }
      // The smallest shift that lines an edge up.
      const auto best = [&](const std::vector<double>& edges, double moved, const std::vector<double>& targets) {
        std::optional<double> shift;
        for (double edge : edges) {
          const output::Snap r = output::snapValue(edge + moved, targets, threshold);
          if (r.snapped && (!shift || std::abs(r.value - edge - moved) < std::abs(*shift))) shift = r.value - edge - moved;
        }
        return shift.value_or(0);
      };
      delta += QPointF(best(edgesX, delta.x(), xs), best(edgesY, delta.y(), ys));
    }
    for (const Member& m : members_) {
      Frame to = m.frame;
      to.cx += delta.x();
      to.cy += delta.y();
      applyAffine(m.item, m.snapshot, m.frame, to, false);
    }
  } else if (drag_ == Drag::Scale) {
    const int k = handle_.index, sx = kSigns[k][0], sy = kSigns[k][1];
    const QPointF fixed = corner(frame_, k, -1, -1), d = rotated(at - fixed, -frame_.rot);
    double w = std::max(1.0, d.x() * sx), h = std::max(1.0, d.y() * sy);
    if (shift && frame_.w > 0 && frame_.h > 0) { const double s = std::max(w / frame_.w, h / frame_.h); w = frame_.w * s; h = frame_.h * s; }
    const QPointF c = fixed + rotated({sx * w / 2, sy * h / 2}, frame_.rot);
    transformTo({c.x(), c.y(), w, h, frame_.rot});
  } else if (drag_ == Drag::Rotate) {
    const double a0 = std::atan2(start_.y() - frame_.cy, start_.x() - frame_.cx), a = std::atan2(at.y() - frame_.cy, at.x() - frame_.cx);
    Frame to = frame_;
    to.rot += a - a0;
    if (shift) to.rot = std::round(to.rot / (kPi / 12)) * (kPi / 12);
    transformTo(to);
  } else if (drag_ == Drag::Point) {
    QPointF to = at;
    if (snap && handle_.part.isEmpty()) {
      std::vector<double> xs, ys;
      snapTargets(editor_->selectedItems(), &xs, &ys);
      to = {output::snapValue(at.x(), xs, threshold).value, output::snapValue(at.y(), ys, threshold).value};
    }
    setHandle(handle_, to, mirror_);
  }
  editor_->changed(false);
}

void OutputStage::mouseReleaseEvent(QMouseEvent*) {
  const Drag drag = drag_;
  drag_ = Drag::None;
  current_.reset();
  members_.clear();
  if (drag == Drag::Marquee) {
    const QRectF box = QRectF(start_, end_).normalized();
    if (box.width() > 1 || box.height() > 1) {
      std::vector<OutputItem> items = additive_ ? editor_->selectedItems() : std::vector<OutputItem>();
      for (const OutputItem& item : itemsFrontFirst()) {
        const output::Rect b = output::polygonBounds(plain(outline(item.kind, item.index)));
        const double cx = b.x + b.width / 2, cy = b.y + b.height / 2;
        if (cx >= box.left() && cx <= box.right() && cy >= box.top() && cy <= box.bottom() && std::find(items.begin(), items.end(), item) == items.end()) items.push_back(item);
      }
      editor_->selectItems(items);
    }
  } else if (drag != Drag::None && moved_) editor_->refresh();
  update();
}

void OutputStage::mouseDoubleClickEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) return;
  if (drawing_) { finishDrawing(); return; }
  if (editor_->mode() != QLatin1String("points") || editor_->selectedItems().size() != 1) return;
  if (const auto hit = hitHandle(event->position())) {
    if (removePoint(*hit)) editor_->changed(true);
    return;
  }
  QString kind;
  for (const Handle& handle : pointHandles())
    if (handle.part.isEmpty() && handle.kind != QLatin1String("corner") && handle.kind != QLatin1String("warp")) kind = handle.kind;
  if (!kind.isEmpty() && insertPoint(kind, toContent(event->position()), 8 / view().scale)) editor_->changed(true);
}

void OutputStage::wheelEvent(QWheelEvent* event) {
  const QPointF before = toContent(event->position());
  if (!event->angleDelta().y()) return;
  zoom_ = std::clamp(zoom_ * std::pow(1.15, event->angleDelta().y() / 120.0), 0.2, 20.0);
  pan_ += event->position() - toWidget(before);  // the point under the cursor stays there
  event->accept();
  update();
}

// ---- Keyboard

void OutputStage::nudge(double dx, double dy) {
  if (editor_->selectedItems().empty()) return;
  if (editor_->mode() == QLatin1String("points")) {
    for (const Handle& handle : pointHandles())
      if (handle.kind == activeKind_ && handle.index == activeIndex_ && handle.part == activePart_) {
        editor_->checkpoint();
        setHandle(handle, handle.at + QPointF(dx, dy), true);
        editor_->changed(false);
        editor_->refresh();
        return;
      }
  }
  const auto items = transformable();
  if (items.empty()) return;
  editor_->checkpoint();
  for (const OutputItem& item : items) {
    const Frame from = frameOf(item);
    Frame to = from;
    to.cx += dx;
    to.cy += dy;
    applyAffine(item, fresh(*editor_->itemValue(item)), from, to, false);
  }
  editor_->changed(false);
  editor_->refresh();
}

void OutputStage::keyPressEvent(QKeyEvent* event) {
  if (event->matches(QKeySequence::Undo)) { editor_->undo(); return; }
  if (event->matches(QKeySequence::Redo) || (event->key() == Qt::Key_Y && event->modifiers() == Qt::ControlModifier)) { editor_->redo(); return; }
  if (event->key() == Qt::Key_D && event->modifiers() == Qt::ControlModifier) { editor_->duplicateSelection(); return; }
  const double step = event->modifiers().testFlag(Qt::ShiftModifier) ? 10 : 1;
  switch (event->key()) {
    case Qt::Key_Delete:
    case Qt::Key_Backspace:
      if (editor_->mode() == QLatin1String("points") && activeIndex_ >= 0) {
        if (removePoint({activeKind_, activeIndex_, {}, activePart_, {}})) editor_->changed(true);
      } else if (!editor_->selectedItems().empty()) editor_->deleteSelection();
      return;
    case Qt::Key_Escape:
      if (drawing_) { cancelDrawing(); return; }
      if (activeIndex_ >= 0) { clearActivePoint(); return; }
      break;  // closes the editor
    case Qt::Key_Return:
    case Qt::Key_Enter:
      if (drawing_) finishDrawing();
      return;
    case Qt::Key_Space: space_ = true; return;
    case Qt::Key_Left: nudge(-step, 0); return;
    case Qt::Key_Right: nudge(step, 0); return;
    case Qt::Key_Up: nudge(0, -step); return;
    case Qt::Key_Down: nudge(0, step); return;
    default: break;
  }
  QWidget::keyPressEvent(event);
}

void OutputStage::keyReleaseEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) { space_ = false; return; }
  QWidget::keyReleaseEvent(event);
}

// ---- Painting

void OutputStage::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.fillRect(rect(), QColor(24, 24, 28));
  const QSizeF size = content();
  const QRectF frame(toWidget({0, 0}), toWidget({size.width(), size.height()}));
  if (input() && !editor_->preview().isNull()) painter.drawImage(frame, editor_->preview());
  else if (const QImage* mapped = input() ? nullptr : editor_->screenPreview()) { painter.setRenderHint(QPainter::SmoothPixmapTransform); painter.drawImage(frame, *mapped); }
  else painter.fillRect(frame, QColor(40, 40, 46));
  painter.setPen(QPen(QColor(120, 120, 130), 1));
  painter.setBrush(Qt::NoBrush);
  painter.drawRect(frame);
  Value* screen = editor_->screenValue(editor_->selection().screen);
  if (!screen) return;
  const auto polygonOf = [this](const std::vector<QPointF>& points) {
    QPolygonF polygon;
    for (const QPointF& p : points) polygon << toWidget(p);
    return polygon;
  };
  const QColor accent(132, 255, 212), violet(201, 168, 255);
  const auto selected = editor_->selectedItems();
  auto items = itemsFrontFirst();
  for (auto it = items.rbegin(); it != items.rend(); ++it) {
    const Value* value = editor_->itemValue(*it);
    const bool slice = it->kind == QLatin1String("slice"), isSelected = std::find(selected.begin(), selected.end(), *it) != selected.end();
    const QColor color = slice ? QColor(QString::fromLatin1(kColors[it->index % 8])) : violet;
    const auto points = outline(it->kind, it->index);
    if (points.size() < 2) continue;
    const bool broken = slice && str(value->find("type")) == QLatin1String("polygon") && !output::isSimplePolygon(outputjson::points(value->find("input")->find("points")));
    painter.setOpacity(flag(value->find("enabled")) ? 1 : 0.35);
    QColor fill = color;
    fill.setAlphaF(isSelected ? 0.16f : 0.07f);
    painter.setBrush(slice ? QBrush(fill) : QBrush(Qt::NoBrush));
    painter.setPen(QPen(broken ? QColor(255, 77, 77) : isSelected ? QColor(Qt::white) : color, isSelected ? 2 : 1.25, slice ? Qt::SolidLine : Qt::DashLine));
    painter.drawPolygon(polygonOf(points));
    painter.setBrush(Qt::NoBrush);
    if (const Value* mask = value->find("mask"); slice && input() && mask && flag(mask->find("enabled"))) {
      painter.setPen(QPen(violet, 1, Qt::DashLine));
      painter.drawPolygon(polygonOf(flat(mask->find("points"), str(mask->find("mode")), 16)));
    }
    const Value* warp = slice ? value->find("output")->find("warp") : nullptr;
    const QString mode = warp ? str(warp->find("mode")) : QString();
    if (!input() && isSelected && (mode == QLatin1String("grid") || mode == QLatin1String("bezier")))
      if (const auto h = output::quadHomography(outputjson::points(value->find("output")->find("corners"))))
        if (const auto parsed = output::fromjson::warp(warp)) {
          const output::WarpEvaluator evaluate = output::createWarpEvaluator(&*parsed);
          painter.setPen(QPen(QColor(132, 255, 212, 115), 1));
          const auto line = [&](double at, bool column) {
            std::vector<QPointF> list;
            for (int k = 0; k <= 16; ++k) {
              const output::Point p = column ? evaluate(at, k / 16.0) : evaluate(k / 16.0, at), q = output::applyHomography(*h, p.x, p.y);
              list.push_back({q.x, q.y});
            }
            painter.drawPolyline(polygonOf(list));
          };
          for (int i = 0; i < parsed->cols; ++i) line(double(i) / (parsed->cols - 1), true);
          for (int j = 0; j < parsed->rows; ++j) line(double(j) / (parsed->rows - 1), false);
        }
    const output::Rect b = output::polygonBounds(plain(points));
    painter.setPen(color);
    painter.drawText(toWidget({b.x, b.y}) + QPointF(5, 15), str(value->find("name")));
    painter.setOpacity(1);
  }

  const bool transform = editor_->mode() == QLatin1String("transform");
  const auto around = current_ ? current_ : selectionFrame();
  if (around && (transform || selected.size() > 1)) {
    QPolygonF box;
    for (int k = 0; k < 4; ++k) box << toWidget(corner(*around, k));
    painter.setPen(QPen(accent, 1, selected.size() > 1 ? Qt::DashLine : Qt::SolidLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawPolygon(box);
  }
  for (const Handle& handle : handles()) {
    const QPointF at = toWidget(handle.at);
    const bool active = !transform && handle.kind == activeKind_ && handle.index == activeIndex_ && handle.part == activePart_;
    if (!handle.part.isEmpty() || handle.kind == QLatin1String("rotate")) {
      painter.setPen(QPen(transform ? accent : violet, 1));
      painter.drawLine(toWidget(handle.anchor), at);
    }
    painter.setPen(QPen(accent, 1.5));
    const bool square = handle.kind == QLatin1String("scale") || handle.kind == QLatin1String("corner");
    painter.setBrush(active ? QColor(Qt::white) : handle.kind == QLatin1String("corner") || handle.kind == QLatin1String("rotate") ? accent : !handle.part.isEmpty() ? violet : QColor(17, 46, 36));
    const double r = handle.kind == QLatin1String("corner") ? 7 : square || handle.kind == QLatin1String("rotate") ? 5 : handle.part.isEmpty() ? 4.5 : 3.5;
    if (square) painter.drawRect(QRectF(at.x() - r, at.y() - r, r * 2, r * 2));
    else painter.drawEllipse(at, r, r);
  }
  if (drawing_ && !drawing_->empty()) {
    painter.setPen(QPen(QColor(255, 212, 92), 1.5));
    painter.setBrush(QColor(255, 212, 92));
    painter.drawPolyline(polygonOf(*drawing_));
    for (const QPointF& p : *drawing_) painter.drawRect(QRectF(toWidget(p) - QPointF(3, 3), QSizeF(6, 6)));
  }
  if (drag_ == Drag::Marquee) {
    painter.setPen(QPen(accent, 1, Qt::DashLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(QRectF(toWidget(start_), toWidget(end_)).normalized());
  }
}

}  // namespace prism::ui
