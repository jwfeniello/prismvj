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
  // embedded: a panel of the window instead of a dialog. Then choosing emits picked().
  explicit EffectBrowser(QWidget* parent = nullptr, logic::Registry::Kind kind = logic::Registry::Kind::Effect, bool embedded = false);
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

 signals:
  void picked(const QString& type, const QString& preset);
  // One was clicked: the preview monitor shows it over the composition.
  void looked(const QString& type, const QString& preset);

 private:
  QLineEdit* search_;
  QTreeWidget* tree_;
  QString chosen_;
  logic::Registry::Kind kind_;
  bool flat_ = false;
  QPushButton* remove_ = nullptr;
  QLabel* status_ = nullptr;

  void populate();
};

}  // namespace prism::ui
