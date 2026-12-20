#include "theme.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPushButton>
#include <QSlider>
#include <QStyleFactory>
#include <QStyleOption>
#include <QToolButton>

#include <algorithm>

namespace prism::ui::theme {

namespace {
int handleOf(const QWidget* widget) { return widget && widget->property("wide").toBool() ? 13 : kHandle; }
}  // namespace

QFont font(double scale, bool bold) {
  QFont out(QStringList{QStringLiteral("Verdana"), QStringLiteral("DejaVu Sans"), QStringLiteral("Segoe UI"), QStringLiteral("sans-serif")});
  out.setPointSizeF(7.8 * scale);
  out.setHintingPreference(QFont::PreferNoHinting);
  out.setBold(bold);
  return out;
}

void triangle(QPainter& painter, const QRectF& box, bool open, const QColor& color) {
  QPainterPath path;
  const QPointF c = box.center();
  if (open) { path.moveTo(c.x() - 4, c.y() - 2); path.lineTo(c.x() + 4, c.y() - 2); path.lineTo(c.x(), c.y() + 3); }
  else { path.moveTo(c.x() - 2, c.y() - 4); path.lineTo(c.x() - 2, c.y() + 4); path.lineTo(c.x() + 3, c.y()); }
  path.closeSubpath();
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing);
  painter.fillPath(path, color);
  painter.restore();
}

void drawIcon(QPainter& painter, const QRectF& box, Icon icon, const QColor& color, double size) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing);
  painter.translate(box.center());
  painter.scale(size / 10, size / 10);
  painter.setPen(Qt::NoPen);
  painter.setBrush(color);
  const auto arrow = [&](double from, double to) { painter.drawPolygon(QPolygonF{{from, -4}, {from, 4}, {to, 0}}); };
  switch (icon) {
    case Icon::Cross:
      painter.setPen(QPen(color, 1.25));
      painter.drawLine(QPointF(-3.6, -3.6), QPointF(3.6, 3.6));
      painter.drawLine(QPointF(-3.6, 3.6), QPointF(3.6, -3.6));
      break;
    case Icon::Back: arrow(3, -4); break;
    case Icon::Play: arrow(-3, 4); break;
    case Icon::Pause: painter.drawRect(QRectF(-3.6, -4, 2.6, 8)); painter.drawRect(QRectF(1, -4, 2.6, 8)); break;
    case Icon::Previous: painter.drawRect(QRectF(-4, -4, 1.5, 8)); arrow(3.5, -2.5); break;
    case Icon::Next: painter.drawRect(QRectF(2.5, -4, 1.5, 8)); arrow(-3.5, 2.5); break;
    case Icon::Restart: {
      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen(color, 1.5));
      painter.drawArc(QRectF(-3.8, -3.8, 7.6, 7.6), 60 * 16, -300 * 16);
      painter.setPen(Qt::NoPen);
      painter.setBrush(color);
      painter.drawPolygon(QPolygonF{{0.2, -5.6}, {4.6, -3.6}, {0.8, -1}});
      break;
    }
    case Icon::Search:
      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen(color, 1.7));
      painter.drawEllipse(QPointF(-1, -1), 3.4, 3.4);
      painter.drawLine(QPointF(1.6, 1.6), QPointF(4.8, 4.8));
      break;
  }
  painter.restore();
}

QIcon icon(Icon which, const QColor& color, const QColor& on, double size) {
  QIcon out;
  for (const auto& [mode, state, shade] : {std::tuple{QIcon::Normal, QIcon::Off, color}, {QIcon::Normal, QIcon::On, on}, {QIcon::Disabled, QIcon::Off, QColor(0x50, 0x50, 0x50)}}) {
    QPixmap picture(32, 32);
    picture.setDevicePixelRatio(2);
    picture.fill(Qt::transparent);
    QPainter painter(&picture);
    drawIcon(painter, {0, 0, 16, 16}, which, shade, size);
    painter.end();
    out.addPixmap(picture, mode, state);
  }
  return out;
}

void drawWave(QPainter& painter, const QRectF& box, const QByteArray& peaks, const QColor& color) {
  if (peaks.isEmpty() || box.width() < 2) return;
  const int columns = static_cast<int>(box.width());
  for (int x = 0; x < columns; ++x) {
    const int from = static_cast<int>(x * peaks.size() / columns), to = std::max(from + 1, static_cast<int>((x + 1) * peaks.size() / columns));
    int peak = 0;
    for (int i = from; i < to && i < peaks.size(); ++i) peak = std::max(peak, static_cast<int>(static_cast<unsigned char>(peaks[i])));
    const double half = std::max(0.5, peak / 255.0 * box.height() / 2);
    painter.fillRect(QRectF(box.x() + x, box.center().y() - half, 1, 2 * half), color);
  }
}

void markAudio(QWidget* slider) { slider->setProperty("audio", true); }

void apply(QApplication& app) {
  app.setStyle(new Style);
  QPalette p;
  p.setColor(QPalette::Window, QColor(0x11, 0x11, 0x11));
  p.setColor(QPalette::WindowText, kText);
  p.setColor(QPalette::Base, kPanel);
  p.setColor(QPalette::AlternateBase, kRow);
  p.setColor(QPalette::Text, kText);
  p.setColor(QPalette::Button, kButton);
  p.setColor(QPalette::ButtonText, kText);
  p.setColor(QPalette::BrightText, Qt::white);
  p.setColor(QPalette::Highlight, kAccent);
  p.setColor(QPalette::HighlightedText, kOnAccent);
  p.setColor(QPalette::PlaceholderText, kMuted);
  p.setColor(QPalette::ToolTipBase, kHeader);
  p.setColor(QPalette::ToolTipText, kText);
  p.setColor(QPalette::Link, kAccent);
  p.setColor(QPalette::Light, QColor(0x46, 0x46, 0x46));
  p.setColor(QPalette::Midlight, QColor(0x3c, 0x3c, 0x3c));
  p.setColor(QPalette::Mid, QColor(0x22, 0x22, 0x22));
  p.setColor(QPalette::Dark, QColor(0x10, 0x10, 0x10));
  p.setColor(QPalette::Shadow, Qt::black);
  for (const QPalette::ColorRole role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) p.setColor(QPalette::Disabled, role, QColor(0x5a, 0x5a, 0x5a));
  p.setColor(QPalette::Disabled, QPalette::Highlight, QColor(0x3c, 0x3c, 0x3c));
  app.setPalette(p);
  app.setFont(font());
}

Style::Style() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}

void Style::polish(QWidget* widget) {
  QProxyStyle::polish(widget);
  if (qobject_cast<QAbstractButton*>(widget) || qobject_cast<QComboBox*>(widget) || qobject_cast<QSlider*>(widget)) widget->setAttribute(Qt::WA_Hover);
}

int Style::pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const {
  switch (metric) {
    case PM_SliderThickness: case PM_SliderControlThickness: return 17;
    case PM_SliderLength: return handleOf(widget);
    case PM_ScrollBarExtent: return 10;
    case PM_ScrollBarSliderMin: return 24;
    case PM_SplitterWidth: return 3;
    case PM_IndicatorWidth: case PM_IndicatorHeight: return 12;
    case PM_CheckBoxLabelSpacing: return 6;
    case PM_ButtonMargin: return 8;
    case PM_ButtonShiftHorizontal: case PM_ButtonShiftVertical: case PM_FocusFrameHMargin: case PM_FocusFrameVMargin: return 0;
    case PM_LayoutHorizontalSpacing: case PM_LayoutVerticalSpacing: return 4;
    case PM_LayoutLeftMargin: case PM_LayoutRightMargin: case PM_LayoutTopMargin: case PM_LayoutBottomMargin: return 6;
    case PM_MenuBarItemSpacing: return 0;
    case PM_MenuBarVMargin: case PM_MenuBarHMargin: case PM_MenuBarPanelWidth: return 0;
    case PM_TabBarTabHSpace: return widget && widget->property("decks").toBool() ? 34 : 10;
    case PM_TabBarTabVSpace: return 6;
    case PM_TabBarBaseOverlap: case PM_TabBarBaseHeight: case PM_TabBarTabShiftHorizontal: case PM_TabBarTabShiftVertical: return 0;
    case PM_DockWidgetTitleMargin: return 4;
    case PM_SmallIconSize: return 14;
    default: return QProxyStyle::pixelMetric(metric, option, widget);
  }
}

int Style::styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const {
  switch (hint) {
    case SH_Slider_AbsoluteSetButtons: return Qt::LeftButton;  // a click goes there
    case SH_Slider_PageSetButtons: return Qt::NoButton;
    case SH_ComboBox_Popup: return 0;
    case SH_EtchDisabledText: case SH_DitherDisabledText: return 0;
    case SH_UnderlineShortcut: return 0;
    default: return QProxyStyle::styleHint(hint, option, widget, data);
  }
}

QSize Style::sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size, const QWidget* widget) const {
  QSize out = QProxyStyle::sizeFromContents(type, option, size, widget);
  switch (type) {
    case CT_PushButton: return {size.width() + 18, std::max(19, size.height() + 6)};
    case CT_ToolButton: return {std::max(20, size.width() + 8), std::max(19, size.height() + 5)};
    case CT_ComboBox: return {size.width() + 24, 17};
    case CT_CheckBox: return {out.width(), 17};
    case CT_LineEdit: return {out.width(), 20};
    case CT_SpinBox: return {out.width(), 17};
    case CT_MenuBarItem: return {size.width() + 22, 18};
    case CT_MenuItem: return {out.width() + 8, option && static_cast<const QStyleOptionMenuItem*>(option)->menuItemType == QStyleOptionMenuItem::Separator ? 5 : 22};
    case CT_TabBarTab: return {out.width(), 20};
    case CT_ItemViewItem: return {out.width(), std::max(out.height(), 23)};
    default: return out;
  }
}

QRect Style::subControlRect(ComplexControl control, const QStyleOptionComplex* option, SubControl sub, const QWidget* widget) const {
  if (control == CC_Slider) {
    if (const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option)) {
      const QRect r = slider->rect;
      if (sub == SC_SliderGroove) return r;
      if (sub == SC_SliderHandle) {
        const bool across = slider->orientation == Qt::Horizontal;
        const int at = sliderPositionFromValue(slider->minimum, slider->maximum, slider->sliderPosition, (across ? r.width() : r.height()) - handleOf(widget), slider->upsideDown);
        return across ? QRect(r.x() + at, r.y(), handleOf(widget), r.height()) : QRect(r.x(), r.y() + at, r.width(), handleOf(widget));
      }
    }
  }
  if (control == CC_SpinBox) {
    if (const auto* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option)) {
      const QRect r = spin->rect;
      if (spin->buttonSymbols == QAbstractSpinBox::NoButtons) return sub == SC_SpinBoxEditField ? r : sub == SC_SpinBoxFrame ? r : QRect();
      // The value, then - and +.
      const int edit = std::min(std::max(48, r.width() - 44), r.width() - 36);
      switch (sub) {
        case SC_SpinBoxEditField: return {r.x(), r.y(), edit, r.height()};
        case SC_SpinBoxDown: return {r.x() + edit, r.y(), 18, r.height()};
        case SC_SpinBoxUp: return {r.x() + edit + 18, r.y(), 18, r.height()};
        default: return r;
      }
    }
  }
  if (control == CC_ComboBox) {
    const QRect r = option->rect;
    if (sub == SC_ComboBoxEditField) return r.adjusted(4, 0, -16, 0);
    if (sub == SC_ComboBoxArrow) return {r.right() - 15, r.y(), 16, r.height()};
  }
  if (control == CC_ScrollBar) {
    if (const auto* bar = qstyleoption_cast<const QStyleOptionSlider*>(option)) {
      const QRect r = bar->rect;
      const bool across = bar->orientation == Qt::Horizontal;
      const int length = across ? r.width() : r.height(), span = bar->maximum - bar->minimum;
      int size = span > 0 ? static_cast<int>(static_cast<qint64>(length) * bar->pageStep / (span + bar->pageStep)) : length;
      size = std::clamp(size, std::min(24, length), length);
      const int at = sliderPositionFromValue(bar->minimum, bar->maximum, bar->sliderPosition, length - size, bar->upsideDown);
      const auto part = [&](int from, int to) { return across ? QRect(r.x() + from, r.y(), to - from, r.height()) : QRect(r.x(), r.y() + from, r.width(), to - from); };
      switch (sub) {
        case SC_ScrollBarGroove: return r;
        case SC_ScrollBarSlider: return part(at, at + size);
        case SC_ScrollBarSubPage: return part(0, at);
        case SC_ScrollBarAddPage: return part(at + size, length);
        default: return {};
      }
    }
  }
  return QProxyStyle::subControlRect(control, option, sub, widget);
}

QRect Style::subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget) const {
  if (element == SE_LineEditContents) return option->rect.adjusted(widget && qobject_cast<QAbstractSpinBox*>(widget->parentWidget()) ? 2 : 5, 0, -3, 0);
  return QProxyStyle::subElementRect(element, option, widget);
}

void Style::drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget) const {
  const QRect r = option->rect;
  const bool enabled = option->state & State_Enabled, on = option->state & State_On, hover = enabled && (option->state & State_MouseOver), down = option->state & State_Sunken;
  switch (element) {
    case PE_PanelButtonCommand: case PE_PanelButtonTool: case PE_PanelButtonBevel: {
      if (widget)
        if (const QColor swatch = widget->property("swatch").value<QColor>(); swatch.isValid()) { painter->fillRect(r, swatch); return; }
      const bool raised = !(option->state & State_AutoRaise) || hover || on || down;
      if (!raised && !(widget && widget->property("bar").toBool())) return;
      const QColor rest = widget && widget->property("bar").toBool() ? kHeader : kButton;
      painter->fillRect(r, on ? (enabled ? kAccent : kVideo) : down ? kVideo : hover ? kHover : rest);
      return;
    }
    case PE_FrameFocusRect: {
      if (qobject_cast<const QSlider*>(widget)) return;
      painter->save();
      painter->setPen(QColor(0x53, 0x8d, 0x77));
      painter->drawRect(r.adjusted(0, 0, -1, -1));
      painter->restore();
      return;
    }
    case PE_PanelLineEdit: case PE_FrameLineEdit: {
      // Values in rows look like text until they are edited.
      const bool inner = widget && (qobject_cast<QAbstractSpinBox*>(widget->parentWidget()) || widget->property("flat").toBool());
      const bool focus = option->state & State_HasFocus;
      if (inner && !focus) return;
      painter->fillRect(r, Qt::black);
      painter->save();
      painter->setPen(focus ? kVideo : QColor(0x33, 0x33, 0x33));
      painter->drawRect(r.adjusted(0, 0, -1, -1));
      painter->restore();
      return;
    }
    case PE_IndicatorCheckBox: case PE_IndicatorRadioButton: case PE_IndicatorItemViewItemCheck: {
      const QRect box(r.x(), r.y() + (r.height() - 12) / 2, 12, 12);
      const bool checked = on || (option->state & State_NoChange);
      painter->fillRect(box, checked ? (enabled ? kAccent : kVideo) : QColor(0x08, 0x08, 0x08));
      painter->save();
      painter->setRenderHint(QPainter::Antialiasing);
      if (checked) {
        painter->setPen(QPen(kOnAccent, 1.8));
        painter->drawPolyline(QPolygonF{{box.x() + 2.8, box.y() + 6.2}, {box.x() + 5.2, box.y() + 8.8}, {box.x() + 9.6, box.y() + 3.4}});
      } else {
        painter->setRenderHint(QPainter::Antialiasing, false);
        painter->setPen(hover ? kVideo : QColor(0x48, 0x48, 0x48));
        painter->drawRect(box.adjusted(0, 0, -1, -1));
      }
      painter->restore();
      return;
    }
    case PE_IndicatorBranch:
      if (option->state & State_Children) triangle(*painter, r, option->state & State_Open, kMuted);
      return;
    case PE_IndicatorArrowDown: triangle(*painter, r, true, kMuted); return;
    case PE_IndicatorArrowRight: triangle(*painter, r, false, kMuted); return;
    case PE_PanelMenu: case PE_FrameMenu:
      painter->fillRect(r, QColor(0x2b, 0x2b, 0x2b));
      painter->save();
      painter->setPen(Qt::black);
      painter->drawRect(r.adjusted(0, 0, -1, -1));
      painter->restore();
      return;
    case PE_Frame: case PE_FrameTabWidget: case PE_FrameGroupBox: case PE_FrameStatusBarItem: case PE_FrameTabBarBase: return;
    case PE_PanelItemViewRow:
      if (option->state & State_Selected) painter->fillRect(r, option->state & State_Enabled ? kAccent : kVideo);
      return;
    case PE_PanelItemViewItem: {
      const bool selected = option->state & State_Selected;
      if (selected) painter->fillRect(r, option->state & State_Enabled ? kAccent : kVideo);
      else if (hover) painter->fillRect(r, QColor(0x1d, 0x1d, 0x1d));
      return;
    }
    default: QProxyStyle::drawPrimitive(element, option, painter, widget);
  }
}

void Style::drawControl(ControlElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget) const {
  const QRect r = option->rect;
  switch (element) {
    case CE_PushButtonLabel: case CE_PushButton: {
      if (element == CE_PushButton) break;
      if (widget && widget->property("swatch").value<QColor>().isValid()) return;
      QStyleOptionButton copy(*static_cast<const QStyleOptionButton*>(option));
      if (copy.state & State_On) copy.palette.setColor(QPalette::ButtonText, kOnAccent);
      QProxyStyle::drawControl(element, &copy, painter, widget);
      return;
    }
    case CE_ToolButtonLabel: {
      QStyleOptionToolButton copy(*static_cast<const QStyleOptionToolButton*>(option));
      if (copy.state & State_On) copy.palette.setColor(QPalette::ButtonText, kOnAccent);
      copy.state &= ~(State_Sunken);
      QProxyStyle::drawControl(element, &copy, painter, widget);
      return;
    }
    case CE_ComboBoxLabel: {
      const auto* combo = static_cast<const QStyleOptionComboBox*>(option);
      painter->save();
      painter->setPen(combo->palette.color(combo->state & State_Enabled ? QPalette::Active : QPalette::Disabled, QPalette::ButtonText));
      const QRect text = subControlRect(CC_ComboBox, combo, SC_ComboBoxEditField, widget);
      painter->drawText(text, Qt::AlignVCenter | Qt::AlignLeft, combo->fontMetrics.elidedText(combo->currentText, Qt::ElideRight, text.width()));
      painter->restore();
      return;
    }
    case CE_Splitter:
      painter->fillRect(r, option->state & State_MouseOver ? kVideo : kBack);
      return;
    case CE_MenuBarEmptyArea: painter->fillRect(r, kBar); return;
    case CE_MenuBarItem: {
      const auto* item = static_cast<const QStyleOptionMenuItem*>(option);
      const bool active = option->state & (State_Selected | State_Sunken);
      painter->fillRect(r, active ? kHover : kBar);
      painter->save();
      painter->setPen(active ? kText : kMuted);
      painter->drawText(r, Qt::AlignCenter | Qt::TextHideMnemonic, item->text);
      painter->restore();
      return;
    }
    case CE_MenuItem: {
      QStyleOptionMenuItem copy(*static_cast<const QStyleOptionMenuItem*>(option));
      if (copy.menuItemType == QStyleOptionMenuItem::Separator) { painter->fillRect(r.adjusted(6, r.height() / 2, -6, -r.height() / 2), QColor(0x44, 0x44, 0x44)); return; }
      const bool enabled = copy.state & State_Enabled, active = (copy.state & State_Selected) && enabled;
      if (active) painter->fillRect(r, QColor(0x3d, 0x5f, 0x54));
      painter->save();
      painter->setPen(enabled ? kText : QColor(0x66, 0x66, 0x66));
      if (copy.checkType != QStyleOptionMenuItem::NotCheckable && copy.checked) {
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(kAccent, 1.8));
        const QPointF c(r.x() + 12, r.center().y() + 0.5);
        painter->drawPolyline(QPolygonF{{c.x() - 4, c.y()}, {c.x() - 1, c.y() + 3}, {c.x() + 4, c.y() - 4}});
        painter->setPen(enabled ? kText : QColor(0x66, 0x66, 0x66));
      }
      const QStringList parts = copy.text.split(QLatin1Char('\t'));
      painter->setFont(copy.font);
      painter->drawText(r.adjusted(24, 0, -20, 0), Qt::AlignVCenter | Qt::AlignLeft | Qt::TextHideMnemonic, parts.value(0));
      if (parts.size() > 1) { painter->setPen(kMuted); painter->drawText(r.adjusted(24, 0, -14, 0), Qt::AlignVCenter | Qt::AlignRight, parts.at(1)); }
      if (copy.menuItemType == QStyleOptionMenuItem::SubMenu) triangle(*painter, QRectF(r.right() - 16, r.y(), 12, r.height()), false, kMuted);
      painter->restore();
      return;
    }
    case CE_TabBarTabShape: {
      const auto* tab = static_cast<const QStyleOptionTab*>(option);
      const bool selected = tab->state & State_Selected, decks = widget && widget->property("decks").toBool();
      painter->fillRect(r, kBack);
      painter->fillRect(r.adjusted(0, 0, -1, 0), selected ? (decks ? kAccent : kFill) : decks ? (tab->state & State_MouseOver ? kHover : kButton) : (tab->state & State_MouseOver ? QColor(0x1a, 0x1a, 0x1a) : kPanel));
      return;
    }
    case CE_TabBarTabLabel: {
      const auto* tab = static_cast<const QStyleOptionTab*>(option);
      const bool selected = tab->state & State_Selected, decks = widget && widget->property("decks").toBool();
      painter->save();
      painter->setPen(selected && decks ? kOnAccent : kText);
      painter->drawText(r, Qt::AlignCenter | Qt::TextHideMnemonic, tab->text);
      painter->restore();
      return;
    }
    case CE_HeaderSection: painter->fillRect(r, kHeader); return;
    case CE_ShapedFrame: {
      const auto* frame = qstyleoption_cast<const QStyleOptionFrame*>(option);
      if (frame && (frame->frameShape == QFrame::HLine || frame->frameShape == QFrame::VLine)) painter->fillRect(r, kBack);
      return;
    }
    default: break;
  }
  QProxyStyle::drawControl(element, option, painter, widget);
}

void Style::drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* painter, const QWidget* widget) const {
  const bool enabled = option->state & State_Enabled;
  if (control == CC_Slider) {
    const auto* slider = static_cast<const QStyleOptionSlider*>(option);
    const QRect r = slider->rect, handle = subControlRect(CC_Slider, slider, SC_SliderHandle, widget);
    painter->fillRect(r, kTrough);
    if (enabled) {
      if (slider->orientation == Qt::Horizontal) painter->fillRect(slider->upsideDown ? QRect(handle.left(), r.y(), r.right() - handle.left() + 1, r.height()) : QRect(r.x(), r.y(), handle.left() - r.x(), r.height()), kFill);
      else painter->fillRect(QRect(r.x(), handle.top(), r.width(), r.bottom() - handle.top() + 1), kFill);
    }
    QColor color = widget && widget->property("audio").toBool() ? kAudio : kVideo;
    if (!enabled) color = QColor(0x2f, 0x2f, 0x2f);
    else if (option->state & (State_Sunken | State_HasFocus)) color = color.lighter(130);
    painter->fillRect(handle, color);
    return;
  }
  if (control == CC_ComboBox) {
    const auto* combo = static_cast<const QStyleOptionComboBox*>(option);
    const QRect r = combo->rect;
    const bool filled = widget && widget->property("filled").toBool();
    if (filled || (option->state & State_MouseOver && enabled)) painter->fillRect(r, filled ? (option->state & State_MouseOver ? kHover : kButton) : QColor(0x22, 0x22, 0x22));
    // The arrow follows the text, at the same place in every row.
    const int text = combo->fontMetrics.horizontalAdvance(combo->currentText) + 16;
    const int x = filled ? r.right() - 12 : r.x() + std::min(std::max(62, text), r.width() - 12);
    triangle(*painter, QRectF(x - 4, r.y(), 9, r.height()), true, enabled ? kText : kMuted);
    if (option->state & State_HasFocus) { QStyleOptionFocusRect focus; focus.rect = r; drawPrimitive(PE_FrameFocusRect, &focus, painter, widget); }
    return;
  }
  if (control == CC_SpinBox) {
    const auto* spin = static_cast<const QStyleOptionSpinBox*>(option);
    if (spin->buttonSymbols == QAbstractSpinBox::NoButtons) return;
    painter->save();
    for (const auto& [sub, sign, allowed] : {std::tuple{SC_SpinBoxDown, QStringLiteral("-"), QAbstractSpinBox::StepDownEnabled}, {SC_SpinBoxUp, QStringLiteral("+"), QAbstractSpinBox::StepUpEnabled}}) {
      const QRect box = subControlRect(CC_SpinBox, spin, sub, widget);
      if (enabled && (spin->activeSubControls & sub) && (option->state & State_MouseOver)) painter->fillRect(box, kHover);
      painter->setPen(enabled && (spin->stepEnabled & allowed) ? kText : QColor(0x50, 0x50, 0x50));
      painter->drawText(box, Qt::AlignCenter, sign);
    }
    painter->restore();
    return;
  }
  if (control == CC_ToolButton) {
    // No arrow in the corner of buttons with a menu.
    QStyleOptionToolButton copy(*static_cast<const QStyleOptionToolButton*>(option));
    copy.features &= ~QStyleOptionToolButton::HasMenu;
    QProxyStyle::drawComplexControl(control, &copy, painter, widget);
    return;
  }
  if (control == CC_ScrollBar) {
    const auto* bar = static_cast<const QStyleOptionSlider*>(option);
    painter->fillRect(bar->rect, QColor(0x1a, 0x1a, 0x1a));
    if (bar->maximum > bar->minimum) painter->fillRect(subControlRect(CC_ScrollBar, bar, SC_ScrollBarSlider, widget), option->state & State_MouseOver ? QColor(0x4b, 0x4b, 0x4b) : QColor(0x32, 0x32, 0x32));
    return;
  }
  QProxyStyle::drawComplexControl(control, option, painter, widget);
}

}  // namespace prism::ui::theme
