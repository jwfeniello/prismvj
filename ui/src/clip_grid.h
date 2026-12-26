// The clip bank: the composition's row with the column heads, then one row per
// layer (top layer first) with the layer's strip on the left (eject, bypass,
// solo, blend mode, the M/A/V faders, the crossfader bus and what plays now)
// and one clip slot per column of the selected deck. A click on a picture
// triggers the clip, on its name selects it, and on an empty slot clears the
// layer. Groups have a row of their own above their layers.
#pragma once

#include <QAbstractScrollArea>
#include <QHash>
#include <QMenu>
#include <QPixmap>

#include <optional>
#include <string>
#include <vector>

#include "project_state.h"

namespace prism::ui {

class ClipGrid : public QAbstractScrollArea {
  Q_OBJECT

 public:
  // Formats of things dragged here from the browser.
  static constexpr const char* kEffectMime = "application/x-prism-effect";  // "video:<type>" or "audio:<type>"
  static constexpr const char* kSourceMime = "application/x-prism-source";  // a source id
  static constexpr const char* kClipMime = "application/x-prism-clip";      // a clip id

  explicit ClipGrid(ProjectState& state, QWidget* parent = nullptr);

  // Lays the rows out again from the project.
  void rebuild();
  // Shows what plays now, and anything else that has changed.
  void refreshPlayback();
  // The same, ten times a second: draws only where the playing clips are,
  // unless something else has changed since. All of it each time would hold
  // up the monitors, which this window draws too.
  void followPlayback();
  void valuesChanged() { changed_ = true; }

  // Layers, top first; layers of a closed group are left out.
  int rowCount() const { return static_cast<int>(layers_.size()); }
  int columnCount() const { return columns_; }
  // The layer id of a row and the clip id of a slot ("" if empty).
  std::string layerAt(int row) const;
  std::string clipAt(int row, int column) const;
  QString layerName(int row) const;
  QString clipName(int row, int column) const;
  QString slotState(int row, int column);  // "playing", "loaded" or "empty"
  QColor slotColor(int row, int column) const;  // of the name's background

  // What the strips show: the sound fader, and beside the strip how the clip
  // plays and the layer's transition (Preferences).
  struct View { bool audio = true, transport = false, transitions = false; };
  void setView(const View& view);
  const View& view() const { return view_; }

  // Where things are, in viewport coordinates.
  enum class Part { None, Eject, Bypass, Solo, Blend, Name, Av, Volume, Opacity, BusA, BusB, Current, CurrentName,
                    Backward, Pause, Forward, Playhead, TransitionTime, TransitionMode, Slot, SlotName, Column, Fold,
                    MasterEject, MasterBypass, MasterLevel, MasterSpeed, GroupColumn };
  QRect partRect(int row, Part part, int column = 0) const;
  QRect slotRect(int row, int column) const { return partRect(row, Part::Slot, column); }
  QRect layerNameRect(int row) const { return partRect(row, Part::Name); }
  QRect columnRect(int column) const;
  // What a shortcut on this spot drives ("layer/<id>/opacity", "action/column/2"), or "".
  QString shortcutAt(const QPoint& at) const;

  // Pictures of clips (by clip id), shown in their slots.
  void setThumbnail(const QString& clipId, const QImage& picture);
  bool hasThumbnail(const QString& clipId) const { return pictures_.contains(clipId); }
  QImage thumbnail(const QString& clipId) const { return pictures_.contains(clipId) ? pictures_.value(clipId).toImage() : QImage(); }
  // The peaks (0..255) of a clip's sound, drawn over its picture.
  void setWaveform(const QString& clipId, const QByteArray& peaks) { waves_[clipId] = peaks; viewport()->update(); }
  QByteArray waveform(const QString& clipId) const { return waves_.value(clipId); }
  // The master level beside the layer strips, 0..1.
  void setLevel(double level);
  // The column triggered last, or -1.
  int activeColumn() const { return activeColumn_; }
  void setActiveColumn(int column) { activeColumn_ = column; viewport()->update(); }

  // The layer's context menu (add above or below, duplicate, move, groups,
  // remove); the caller owns it.
  QMenu* layerMenu(int row);
  // A clip slot's context menu: add a source to an empty slot, replace or remove a clip.
  QMenu* cellMenu(int row, int column);

  static constexpr int kHead = 276, kFirst = 283, kExtra = 96, kPitch = 88, kSlot = 86, kTop = 22, kRow = 89, kArt = 64, kName = 19, kGroup = 25;
  QSize sizeHint() const override { return {kFirst + 8 * kPitch, kTop + 3 * kRow}; }
  QSize minimumSizeHint() const override { return {400, kTop + kRow}; }

 signals:
  void clipTriggered(const QString& layerId, const QString& clipId);
  // The mouse let go of what it triggered (clips that play while held).
  void clipReleased(const QString& layerId, const QString& clipId);
  void columnReleased(int column);
  // Shift+click: everything in the layer up to here.
  void rangeSelected(const QString& layerId, int column);
  void importRequested(const QString& layerId, int column, bool sequence);
  void effectClipRequested(const QString& layerId, int column);
  void clipSelected(const QString& layerId, const QString& clipId);
  void slotSelected(const QString& layerId, int column);
  void layerCleared(const QString& layerId);
  void layerSelected(const QString& layerId);
  void columnPressed(int column);
  void columnMenu(int column, const QPoint& at);
  void compositionCleared();
  // Layer edits from the context menu; index is in project.layers (0 = bottom).
  void layerAdd(int index);
  void layerDuplicate(const QString& layerId);
  void layerMove(const QString& layerId, int index);
  void layerRemove(const QString& layerId);
  void layerRename(const QString& layerId);
  void groupCreate(const QString& layerId);
  void groupJoin(const QString& layerId, const QString& groupId);
  void groupLeave(const QString& layerId);
  void groupDissolve(const QString& groupId);
  void groupSelected(const QString& groupId);
  void groupCleared(const QString& groupId);
  void groupColumn(const QString& groupId, int column);
  void sourceRequested(const QString& layerId, int column);
  void clipRemove(const QString& layerId, int column);
  void revealRequested(const QString& path);  // the clip's file, in its folder
  // Things dropped: an effect (column -1: on the layer; "" clip: into an empty
  // slot), a source, files, or a clip.
  void effectDropped(const QString& layerId, int column, const QString& clipId, const QString& type, bool audio);
  void sourceDropped(const QString& layerId, int column, const QString& source);
  void filesDropped(const QString& layerId, int column, const QStringList& paths);
  void clipDropped(const QString& layerId, int column, const QString& clipId, bool copy);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dragMoveEvent(QDragMoveEvent* event) override;
  void dragLeaveEvent(QDragLeaveEvent* event) override;
  void dropEvent(QDropEvent* event) override;
  bool viewportEvent(QEvent* event) override;

 private:
  struct Line { std::string id; bool group = false; int y = 0, row = -1; };  // row: of a layer
  struct Hit { Part part = Part::None; int row = -1, column = -1; std::string group; };
  Hit hitTest(const QPoint& at) const;
  const Line* lineOf(int row) const;
  const json::Value* clipIn(int row, int column) const;
  void paintLayer(QPainter& painter, const Line& line, const json::Value& layer);
  void paintSlots(QPainter& painter, const Line& line, const json::Value& layer);
  void paintGroup(QPainter& painter, const Line& line, const json::Value& group);
  void paintPicture(QPainter& painter, const QRect& box, const json::Value& clip) const;
  void button(QPainter& painter, const QRect& box, const QString& text, bool on = false, bool hover = false, double scale = 1) const;
  void dragFader(const QPoint& at);
  QString help(const Hit& hit) const;
  void updateBars();

  // Where the strips end and the first slot begins: the extra controls move them.
  int extra() const { return view_.transport || view_.transitions ? kExtra : 0; }
  int first() const { return kFirst + extra(); }
  const json::Value* playing(int row) const;  // the clip that plays in a layer
  void chooseMode(const std::string& layerId, const char* key, bool transitions, const QPoint& at);
  ProjectState& state_;
  View view_;
  std::vector<Line> lines_;
  std::vector<std::string> layers_;
  int columns_ = 0, height_ = 0, activeColumn_ = -1;
  QHash<QString, QPixmap> pictures_;
  QHash<QString, QByteArray> waves_;
  double level_ = 0;
  bool changed_ = false;  // values, since the last full drawing
  std::string drawn_;     // what played and was selected then
  QRegion painting_;      // what paintEvent draws
  std::string playbackState() const;
  Hit pressed_, hover_, drop_;
  QPoint pressedAt_;
  std::string heldLayer_, heldClip_;
  int heldColumn_ = -1;
  QRect coveredRect(int row, int column) const;
};

}  // namespace prism::ui
