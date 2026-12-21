// The stage of the Advanced Output editor (milestone 3B), the Qt counterpart of
// the stage in the Electron app's output/editor.js: the composition (Input Selection) or the
// selected screen (Output Transformation) with every slice and mask outlined.
// Transform mode scales, rotates and moves the selection, one item or several
// in a shared frame; Edit points mode moves corner pins, warp points, polygon
// and mask points and their bezier handles. Dragging snaps to the edges and
// centres of the stage and of the other items. Shift+click and dragging a
// rectangle select several items; the wheel zooms; the middle button or
// Space+drag pans; arrows nudge.
#pragma once

#include <QPointF>
#include <QString>
#include <QWidget>

#include <optional>
#include <vector>

#include "protocol/json.h"

namespace prism::ui {

class OutputEditor;

// One slice or mask of the current screen.
struct OutputItem {
  QString kind;  // slice, mask
  int index = -1;
  bool operator==(const OutputItem&) const = default;
};

class OutputStage : public QWidget {
  Q_OBJECT
 public:
  explicit OutputStage(OutputEditor* editor);
  QSize sizeHint() const override { return {640, 400}; }

  struct Handle {
    // Transform mode: scale (index 0-3: TL, TR, BR, BL) and rotate. Edit
    // points: corner, warp, ipoly, opoly, mask, smask (a slice mask).
    QString kind;
    int index = 0;
    QPointF at;       // content coordinates
    QString part{};   // a bezier handle: in, out, hu+, hu-, hv+, hv-
    QPointF anchor{}; // the point a bezier handle belongs to
  };
  std::vector<Handle> handles() const;
  // Content coordinates (composition or screen pixels) to widget pixels and back.
  QPointF toWidget(const QPointF& content) const;
  QPointF toContent(const QPointF& widget) const;
  // The outline of slice or mask `index` of the current screen on this tab.
  std::vector<QPointF> outline(const QString& kind, int index) const;

  // Drawing a polygon slice (Input tab) or a mask (Output tab) point by point.
  void startDrawing();
  bool drawing() const { return drawing_.has_value(); }
  void finishDrawing();
  void cancelDrawing();

  // The frame around what transform mode acts on (content pixels, radians).
  struct Frame {
    double cx = 0, cy = 0, w = 0, h = 0, rot = 0;
  };
  std::optional<Frame> selectionFrame() const;
  // Turns the selection around its centre to `degrees` (the group's angle).
  void rotateSelection(double degrees);

  void resetView();
  void clearActivePoint();
  // Forgets the angle of the last group (undo, another project).
  void resetGroupAngle() { groupKey_.clear(); groupDegrees_ = 0; }

 protected:
  void paintEvent(QPaintEvent*) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void keyReleaseEvent(QKeyEvent* event) override;

 private:
  struct View { double scale = 1, ox = 0, oy = 0; };
  struct Member { OutputItem item; json::Value snapshot; Frame frame; };
  enum class Drag { None, Pan, Marquee, Move, Scale, Rotate, Point };

  View view() const;
  QSizeF content() const;
  bool input() const;
  // The selected items this tab can transform.
  std::vector<OutputItem> transformable() const;
  std::vector<OutputItem> itemsFrontFirst() const;
  Frame frameOf(const OutputItem& item) const;
  Frame groupFrame(const std::vector<OutputItem>& items) const;
  QString keyOf(const std::vector<OutputItem>& items) const;
  std::vector<json::Value*> pointSets(const OutputItem& item, json::Value* value) const;
  void applyAffine(const OutputItem& item, const json::Value& snapshot, const Frame& from, const Frame& to, bool group);
  void transformTo(const Frame& to);
  void snapTargets(const std::vector<OutputItem>& exclude, std::vector<double>* xs, std::vector<double>* ys) const;
  std::vector<Handle> pointHandles() const;
  std::optional<Handle> hitHandle(const QPointF& widget) const;
  std::optional<OutputItem> hitItem(const QPointF& content) const;
  void setHandle(const Handle& handle, const QPointF& to, bool mirror);
  json::Value* pathFor(const QString& kind) const;
  bool insertPoint(const QString& kind, const QPointF& at, double threshold);
  bool removePoint(const Handle& handle);
  void nudge(double dx, double dy);

  OutputEditor* editor_;
  double zoom_ = 1;
  QPointF pan_;
  bool space_ = false;
  std::optional<std::vector<QPointF>> drawing_;
  // The active point in Edit points mode (its bezier warp handles show).
  QString activeKind_, activePart_;
  int activeIndex_ = -1;
  // The angle a group of items was last turned to, while it stays selected.
  QString groupKey_;
  double groupDegrees_ = 0;

  Drag drag_ = Drag::None;
  bool moved_ = false, mirror_ = true, additive_ = false;
  QPointF start_, end_, panStart_, pressAt_;
  Handle handle_;
  Frame frame_;
  std::optional<Frame> current_;
  std::vector<Member> members_;
};

}  // namespace prism::ui
