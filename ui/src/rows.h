// The building blocks of the inspectors: section heads that open and close,
// rows with the name on the left and the control beside it, and the title at
// the top of a panel.
#pragma once

#include <QAbstractButton>
#include <QImage>
#include <QWidget>

class QHBoxLayout;
class QLabel;
class QLineEdit;
class QToolButton;
class QVBoxLayout;

namespace prism::ui {

// Rows of one section, in the place of a form layout.
class Rows : public QWidget {
  Q_OBJECT
 public:
  explicit Rows(QWidget* parent = nullptr);
  void addRow(const QString& label, QWidget* control);
  void addRow(const QString& label, QLayout* controls);
  void addRow(QWidget* whole);  // without a name, over the full width
  void clear();
  int rowCount() const;

 private:
  void add(const QString& label, QWidget* control, bool whole);
  QVBoxLayout* layout_;
};

// A section's head: a triangle and its name. Checked: the section is open.
class SectionHead : public QAbstractButton {
  Q_OBJECT
 public:
  enum class Tone { Plain, Video, Audio };
  explicit SectionHead(const QString& title, Tone tone = Tone::Plain, QWidget* parent = nullptr);
  // A control at the right end (a menu, a button).
  void addControl(QWidget* control);
  // Shows `content` while open, and remembers that under `setting`.
  void control(QWidget* content, const QString& setting, bool open);
  QSize sizeHint() const override { return {120, 23}; }

 protected:
  void paintEvent(QPaintEvent*) override;

 private:
  Tone tone_;
  QHBoxLayout* layout_;
};

// The top of a panel: the name (a field, or a plain title), over the clip's
// picture when there is one, and a button for its menu.
class PanelTitle : public QWidget {
  Q_OBJECT
 public:
  PanelTitle(QLineEdit* field, QWidget* parent = nullptr);  // field: null for a plain title
  void setTitle(const QString& title);
  QString title() const;
  void setPicture(const QImage& picture);
  QToolButton* menuButton() const { return menu_; }
  QSize sizeHint() const override { return {200, 35}; }

 protected:
  void paintEvent(QPaintEvent*) override;

 private:
  QLabel* label_ = nullptr;
  QToolButton* menu_;
  QImage picture_;
};

// The small line "Drop effect or mask here." at the end of a panel.
class DropHint : public QWidget {
  Q_OBJECT
 public:
  explicit DropHint(const QString& text, QWidget* parent = nullptr) : QWidget(parent), text_(text) { setMinimumHeight(60); setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding); setCursor(Qt::PointingHandCursor); setToolTip(tr("Click to choose an effect in the browser.")); }

 signals:
  void clicked();

 protected:
  void paintEvent(QPaintEvent*) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  QString text_;
};

// A gear, drawn (fonts differ in how they show one).
QIcon gearIcon(const QColor& color);

}  // namespace prism::ui
