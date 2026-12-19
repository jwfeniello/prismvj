// The catalog browser: video effects or sources by category, with a search
// field. Choosing one (double click or Add) closes it with that id. ISF
// shaders can be imported from disk here (IsfLibrary) and removed again.
#pragma once

#include <QDialog>
#include <QLineEdit>
#include <QTreeWidget>

#include "isf_library.h"
#include "logic/registry.h"

class QLabel;
class QPushButton;

namespace prism::ui {

class EffectBrowser : public QDialog {
  Q_OBJECT

 public:
  explicit EffectBrowser(QWidget* parent = nullptr, logic::Registry::Kind kind = logic::Registry::Kind::Effect);
  // The chosen effect type after exec(), or "".
  QString chosen() const { return chosen_; }
  // Narrows the list to names, ids or categories containing `text`.
  void filter(const QString& text);
  QTreeWidget* tree() const { return tree_; }
  int visibleEffects() const;
  // Imports ISF files or folders (the Import buttons, without their dialogs) and lists them.
  std::vector<IsfLibrary::Result> importShaders(const QStringList& paths);
  QLabel* status() const { return status_; }
  QPushButton* removeButton() const { return remove_; }

 private:
  QLineEdit* search_;
  QTreeWidget* tree_;
  QString chosen_;
  logic::Registry::Kind kind_;
  QPushButton* remove_ = nullptr;
  QLabel* status_ = nullptr;

  void populate();
};

}  // namespace prism::ui
