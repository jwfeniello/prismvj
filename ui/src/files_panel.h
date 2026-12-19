// The files browser (docs/cpp-port-plan.md, 3B): a folder's images and movies;
// choosing one (double click or "Add to layer") puts it in the selected
// layer's first empty slot.
#pragma once

#include <QFileSystemModel>
#include <QLineEdit>
#include <QTreeView>
#include <QWidget>

namespace prism::ui {

class FilesPanel : public QWidget {
  Q_OBJECT

 public:
  explicit FilesPanel(QWidget* parent = nullptr);
  void setFolder(const QString& folder);
  QString folder() const;
  QTreeView* view() const { return view_; }
  QFileSystemModel* model() const { return model_; }
  // The clip kind for a file ("image" or "video"), or "" if it is not media.
  static QString kindOf(const QString& path);

 signals:
  void fileChosen(const QString& path);

 private:
  void choose(const QModelIndex& index);
  QLineEdit* path_;
  QFileSystemModel* model_;
  QTreeView* view_;
};

}  // namespace prism::ui
