#include "clip_grid.h"

#include <QHeaderView>

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
constexpr int kClipRole = Qt::UserRole + 1, kLabelRole = Qt::UserRole + 2;
const QColor kPlaying(46, 160, 90), kLoaded(52, 56, 66), kEmpty(28, 30, 34);
}  // namespace

ClipGrid::ClipGrid(ProjectState& state, QWidget* parent) : QTableWidget(parent), state_(state) {
  setObjectName(QStringLiteral("clipGrid"));
  setEditTriggers(QAbstractItemView::NoEditTriggers);
  setSelectionMode(QAbstractItemView::SingleSelection);
  setSelectionBehavior(QAbstractItemView::SelectItems);
  horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
  verticalHeader()->setDefaultSectionSize(56);
  setMinimumHeight(120);
  connect(this, &QTableWidget::cellClicked, this, [this](int row, int column) {
    const std::string layerId = layerAt(row);
    if (layerId.empty()) return;
    emit layerSelected(QString::fromStdString(layerId));
    const std::string clipId = clipAt(row, column);
    if (clipId.empty()) emit layerCleared(QString::fromStdString(layerId));
    else emit clipTriggered(QString::fromStdString(layerId), QString::fromStdString(clipId));
  });
  setContextMenuPolicy(Qt::CustomContextMenu);
  connect(this, &QWidget::customContextMenuRequested, this, [this](const QPoint& at) {
    const QModelIndex index = indexAt(at);
    if (!index.isValid()) return;
    QMenu* menu = cellMenu(index.row(), index.column());
    menu->exec(viewport()->mapToGlobal(at));
    menu->deleteLater();
  });
  verticalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(verticalHeader(), &QHeaderView::customContextMenuRequested, this, [this](const QPoint& at) {
    const int row = verticalHeader()->logicalIndexAt(at);
    if (row < 0) return;
    QMenu* menu = layerMenu(row);
    menu->exec(verticalHeader()->viewport()->mapToGlobal(at));
    menu->deleteLater();
  });
  connect(verticalHeader(), &QHeaderView::sectionClicked, this, [this](int row) {
    const std::string layerId = layerAt(row);
    if (!layerId.empty()) emit layerSelected(QString::fromStdString(layerId));
  });
}

std::string ClipGrid::layerAt(int row) const { return row >= 0 && row < static_cast<int>(layers_.size()) ? layers_[static_cast<std::size_t>(row)] : std::string(); }

std::string ClipGrid::clipAt(int row, int column) const {
  const QTableWidgetItem* cell = item(row, column);
  return cell ? cell->data(kClipRole).toString().toStdString() : std::string();
}

QMenu* ClipGrid::layerMenu(int row) {
  auto* menu = new QMenu(this);
  menu->setObjectName(QStringLiteral("layerMenu"));
  const QString layerId = QString::fromStdString(layerAt(row));
  const int index = state_.layerIndex(layerId.toStdString());  // rows are top-down
  const int count = static_cast<int>(layers_.size());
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
  const QString group = QString::fromStdString(state_.groupOf(layerId.toStdString()));
  menu->addAction(tr("New group"), this, [this, layerId] { emit groupCreate(layerId); })->setObjectName(QStringLiteral("groupCreate"));
  const QString above = row > 0 ? QString::fromStdString(state_.groupOf(layerAt(row - 1))) : QString();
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
  const QString layerId = QString::fromStdString(layerAt(row));
  const bool filled = !clipAt(row, column).empty();
  menu->addAction(filled ? tr("Replace with source…") : tr("Add source…"), this, [this, layerId, column] { emit sourceRequested(layerId, column); })
      ->setObjectName(QStringLiteral("addSource"));
  QAction* remove = menu->addAction(tr("Remove clip"), this, [this, layerId, column] { emit clipRemove(layerId, column); });
  remove->setObjectName(QStringLiteral("removeClip"));
  remove->setEnabled(filled);
  return menu;
}

void ClipGrid::rebuild() {
  const auto layers = state_.layersTopDown();
  const int columns = state_.columns();
  clear();
  layers_.clear();
  setRowCount(static_cast<int>(layers.size()));
  setColumnCount(columns);
  QStringList columnLabels;
  for (int column = 0; column < columns; ++column) columnLabels << QString::number(column + 1);
  setHorizontalHeaderLabels(columnLabels);
  QStringList rowLabels;
  for (int row = 0; row < static_cast<int>(layers.size()); ++row) {
    const json::Value& layer = *layers[static_cast<std::size_t>(row)];
    layers_.push_back(text(layer.find("id")).toStdString());
    const json::Value* group = state_.group(text(layer.find("groupId")).toStdString());
    rowLabels << (group ? text(group->find("name")) + QStringLiteral(" › ") : QString()) + text(layer.find("name"));
    for (int column = 0; column < columns; ++column) {
      auto* cell = new QTableWidgetItem();
      if (const json::Value* clip = state_.clipAt(layer, column)) {
        cell->setText(text(clip->find("name")));
        cell->setData(kClipRole, text(clip->find("id")));
        cell->setToolTip(text(clip->find("name")));
        if (const QString label = text(clip->find("labelColor")); !label.isEmpty()) cell->setData(kLabelRole, QColor(label));
      }
      cell->setTextAlignment(Qt::AlignCenter);
      setItem(row, column, cell);
    }
  }
  setVerticalHeaderLabels(rowLabels);
  refreshPlayback();
}

void ClipGrid::refreshPlayback() {
  for (int row = 0; row < rowCount(); ++row) {
    const std::string active = state_.activeClip(layerAt(row));
    for (int column = 0; column < columnCount(); ++column) {
      QTableWidgetItem* cell = item(row, column);
      if (!cell) continue;
      const std::string clipId = cell->data(kClipRole).toString().toStdString();
      const bool playing = !clipId.empty() && clipId == active;
      QColor back = playing ? kPlaying : clipId.empty() ? kEmpty : kLoaded;
      // A label colour tints the clip; while it plays it stays green.
      if (const QColor label = cell->data(kLabelRole).value<QColor>(); label.isValid() && !playing && !clipId.empty())
        back = QColor((back.red() + label.red()) / 2, (back.green() + label.green()) / 2, (back.blue() + label.blue()) / 2);
      cell->setBackground(back);
      cell->setForeground(QColor(236, 238, 244));
      cell->setData(Qt::AccessibleDescriptionRole, playing ? QStringLiteral("playing") : clipId.empty() ? QStringLiteral("empty") : QStringLiteral("loaded"));
    }
  }
}

}  // namespace prism::ui
