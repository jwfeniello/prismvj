#include "rows.h"

#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "theme.h"

namespace prism::ui {

namespace {
// A row: the name, a black line, the control.
class Row : public QWidget {
 public:
  Row(const QString& label, QWidget* control, bool whole, QWidget* parent) : QWidget(parent), label_(label), whole_(whole) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(whole ? 8 : theme::kLabelWidth + 4, whole ? 2 : 3, 7, whole ? 2 : 2);
    layout->setSpacing(4);
    layout->addWidget(control, 1);
    layout->addStrut(theme::kRowHeight - 1 - (whole ? 4 : 5));  // one line, or as high as what is in it
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    setToolTip(control->toolTip());
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.fillRect(rect(), theme::kRow);
    if (whole_) return;
    painter.fillRect(QRect(theme::kLabelWidth, 0, 1, height()), Qt::black);
    painter.setPen(isEnabled() ? theme::kText : theme::kMuted);
    const QRect box(2, 0, theme::kLabelWidth - 8, theme::kRowHeight - 1);
    painter.drawText(box, Qt::AlignVCenter | Qt::AlignRight, fontMetrics().elidedText(label_, Qt::ElideRight, box.width()));
  }

 private:
  QString label_;
  bool whole_;
};
}  // namespace

Rows::Rows(QWidget* parent) : QWidget(parent) {
  layout_ = new QVBoxLayout(this);
  layout_->setContentsMargins(0, 0, 0, 1);
  layout_->setSpacing(1);
}

void Rows::add(const QString& label, QWidget* control, bool whole) { layout_->addWidget(new Row(label, control, whole, this)); }
void Rows::addRow(const QString& label, QWidget* control) { add(label, control, false); }
void Rows::addRow(QWidget* control) { add({}, control, true); }

void Rows::addRow(const QString& label, QLayout* controls) {
  auto* holder = new QWidget(this);
  controls->setContentsMargins(0, 0, 0, 0);
  holder->setLayout(controls);
  add(label, holder, false);
}

int Rows::rowCount() const { return layout_->count(); }

void Rows::clear() {
  while (QLayoutItem* item = layout_->takeAt(0)) {
    // The control whose signal is running may be in there.
    if (QWidget* widget = item->widget()) { widget->hide(); widget->setParent(nullptr); widget->deleteLater(); }
    delete item;
  }
}

// ---------------------------------------------------------------- section heads

SectionHead::SectionHead(const QString& title, Tone tone, QWidget* parent) : QAbstractButton(parent), tone_(tone) {
  setText(title);
  setCheckable(true);
  setChecked(true);
  setAttribute(Qt::WA_Hover);
  setFocusPolicy(Qt::TabFocus);
  setFixedHeight(23);
  layout_ = new QHBoxLayout(this);
  layout_->setContentsMargins(0, 1, 2, 2);
  layout_->setSpacing(2);
  layout_->addStretch(1);
}

void SectionHead::addControl(QWidget* control) { layout_->addWidget(control); }

void SectionHead::control(QWidget* content, const QString& setting, bool open) {
  if (!setting.isEmpty()) open = QSettings().value(setting, open).toBool();
  setChecked(open);
  content->setVisible(open);
  connect(this, &QAbstractButton::toggled, content, [content, setting](bool on) {
    content->setVisible(on);
    if (!setting.isEmpty()) QSettings().setValue(setting, on);
  });
}

void SectionHead::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  const QColor back = tone_ == Tone::Video ? theme::kVideoHead : tone_ == Tone::Audio ? theme::kAudioHead : theme::kHeader;
  painter.fillRect(rect(), Qt::black);
  painter.fillRect(rect().adjusted(0, 0, 0, -1), underMouse() ? back.lighter(115) : back);
  theme::triangle(painter, QRectF(4, 0, 13, height() - 1), isChecked(), theme::kMuted);
  painter.setPen(theme::kText);
  painter.drawText(rect().adjusted(20, 0, -4, -1), Qt::AlignVCenter | Qt::AlignLeft, text());
}

// ---------------------------------------------------------------- titles

PanelTitle::PanelTitle(QLineEdit* field, QWidget* parent) : QWidget(parent) {
  setFixedHeight(35);
  auto* layout = new QHBoxLayout(this);
  layout->setContentsMargins(field ? 8 : 13, 0, 9, 0);
  if (field) {
    field->setParent(this);
    field->setFixedHeight(18);
    field->setMaximumWidth(240);
    field->setMinimumWidth(120);
    layout->addWidget(field, 1);
  } else {
    label_ = new QLabel(this);
    label_->setFont(theme::font(1.06, true));
    layout->addWidget(label_);
  }
  layout->addStretch(1);
  menu_ = new QToolButton(this);
  menu_->setAutoRaise(true);
  menu_->setIcon(gearIcon(theme::kText));
  menu_->setIconSize({12, 12});
  menu_->setPopupMode(QToolButton::InstantPopup);
  menu_->setFixedSize(22, 20);
  layout->addWidget(menu_);
}

void PanelTitle::setTitle(const QString& title) { if (label_) label_->setText(title); }
QString PanelTitle::title() const { return label_ ? label_->text() : QString(); }

void PanelTitle::setPicture(const QImage& picture) {
  // Blurred: down to a few pixels and back up.
  picture_ = picture.isNull() ? QImage() : picture.scaled(24, 14, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).scaled(240, 140, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
  update();
}

void PanelTitle::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.fillRect(rect(), Qt::black);
  const QRect box = rect().adjusted(0, 0, 0, -1);
  painter.fillRect(box, theme::kRow);
  if (picture_.isNull()) return;
  painter.setRenderHint(QPainter::SmoothPixmapTransform);
  painter.setOpacity(0.45);
  painter.drawImage(box, picture_, QRect(0, picture_.height() / 3, picture_.width(), picture_.height() / 4));
}

void DropHint::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setPen(underMouse() ? theme::kMuted : QColor(0x3a, 0x3a, 0x3a));
  painter.drawText(rect().adjusted(0, 18, 0, 0), Qt::AlignHCenter | Qt::AlignTop, text_);
}

void DropHint::mouseReleaseEvent(QMouseEvent* event) { if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint())) emit clicked(); }

QIcon gearIcon(const QColor& color) {
  QIcon out;
  for (const int ratio : {1, 2}) {
    QPixmap picture(12 * ratio, 12 * ratio);
    picture.setDevicePixelRatio(ratio);
    picture.fill(Qt::transparent);
    QPainter painter(&picture);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(6, 6);
    QPainterPath gear;
    gear.addEllipse(QPointF(0, 0), 4.1, 4.1);
    for (int tooth = 0; tooth < 8; ++tooth) {
      QPainterPath one;
      one.addRect(QRectF(-1.1, -5.7, 2.2, 3));
      gear = gear.united(QTransform().rotate(tooth * 45).map(one));
    }
    QPainterPath hole;
    hole.addEllipse(QPointF(0, 0), 1.9, 1.9);
    painter.fillPath(gear.subtracted(hole), color);
    painter.end();
    out.addPixmap(picture);
  }
  return out;
}

}  // namespace prism::ui
