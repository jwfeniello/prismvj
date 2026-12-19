// The ISF Library window (the Electron browser's "ISF Library" tab): search
// editor.isf.video by text, category and sort, filter by type, page through
// the results with thumbnails, and install shaders into the effect and source
// browsers. Each shader belongs to its author; the window says so.
#pragma once

#include <QDialog>

#include "isf_online.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace prism::ui {

class IsfLibraryDialog : public QDialog {
  Q_OBJECT
 public:
  explicit IsfLibraryDialog(QWidget* parent = nullptr);

  // A new search (page 0) with the fields' values, or the next page.
  void search(bool reset = true);
  // Installs the shader in row `row` of the results.
  void install(int row);
  QLineEdit* query() const { return query_; }
  QListWidget* results() const { return list_; }
  QLabel* status() const { return status_; }
  QComboBox* kindFilter() const { return kind_; }
  bool loading() const { return loading_; }

 signals:
  void installed(const QString& definitionId);

 private:
  void show(const IsfOnline::Item& item);
  void refilter();
  void refreshRow(int row);

  QLineEdit* query_ = nullptr;
  QComboBox *sort_ = nullptr, *category_ = nullptr, *kind_ = nullptr;
  QListWidget* list_ = nullptr;
  QLabel* status_ = nullptr;
  QPushButton *install_ = nullptr, *open_ = nullptr, *more_ = nullptr;
  std::vector<IsfOnline::Item> items_;
  int page_ = 0, total_ = 0, pending_ = 0;
  bool loading_ = false;
};

}  // namespace prism::ui
