// The clip bank: one row per layer (top layer first), one column per clip
// slot of the selected deck. Clicking a clip triggers it; clicking an empty
// slot clears the layer, as in Resolume.
#pragma once

#include <QMenu>
#include <QTableWidget>

#include "project_state.h"

namespace prism::ui {

class ClipGrid : public QTableWidget {
  Q_OBJECT

 public:
  explicit ClipGrid(ProjectState& state, QWidget* parent = nullptr);

  // Rebuilds rows and columns from the project.
  void rebuild();
  // Marks the clips that play now.
  void refreshPlayback();
  // The layer id of a row and the clip id of a cell ("" if empty).
  std::string layerAt(int row) const;
  std::string clipAt(int row, int column) const;
  // The layer header's context menu for a row (add above or below, duplicate,
  // move up or down, remove); the caller owns it.
  QMenu* layerMenu(int row);
  // A clip slot's context menu: add a source to an empty slot, replace or remove a clip.
  QMenu* cellMenu(int row, int column);

 signals:
  void clipTriggered(const QString& layerId, const QString& clipId);
  void layerCleared(const QString& layerId);
  void layerSelected(const QString& layerId);
  // Layer edits from the header menu; index is in project.layers (0 = bottom).
  void layerAdd(int index);
  void layerDuplicate(const QString& layerId);
  void layerMove(const QString& layerId, int index);
  void layerRemove(const QString& layerId);
  void groupCreate(const QString& layerId);
  void groupJoin(const QString& layerId, const QString& groupId);
  void groupLeave(const QString& layerId);
  void groupDissolve(const QString& groupId);
  void sourceRequested(const QString& layerId, int column);
  void clipRemove(const QString& layerId, int column);

 private:
  ProjectState& state_;
  std::vector<std::string> layers_;
};

}  // namespace prism::ui
