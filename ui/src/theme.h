// The look of the workspace: colours, the font and the style that draws every
// slider, button, menu box, check box, tab and scroll bar of the application.
// Sizes follow the reference layout: 88 px clip columns, 89 px layer rows and
// 23 px inspector rows.
#pragma once

#include <QColor>
#include <QFont>
#include <QIcon>
#include <QProxyStyle>

class QApplication;
class QPainter;

namespace prism::ui::theme {

inline const QColor kBack(0x00, 0x00, 0x00);       // between panels
inline const QColor kPanel(0x09, 0x09, 0x09);      // empty panel
inline const QColor kRow(0x15, 0x15, 0x14);        // an inspector row
inline const QColor kTrough(0x08, 0x08, 0x08);     // a slider past its handle
inline const QColor kFill(0x2a, 0x2a, 0x2a);       // a slider up to its handle
inline const QColor kHeader(0x2c, 0x2c, 0x2c);     // section heads, tool bar
inline const QColor kBar(0x34, 0x34, 0x34);        // menu bar
inline const QColor kButton(0x3a, 0x3a, 0x3a);     // buttons, names
inline const QColor kHover(0x4b, 0x4b, 0x4b);
inline const QColor kEmptySlot(0x17, 0x17, 0x15);
inline const QColor kBeyond(0x0f, 0x0f, 0x0f);     // past the last column
inline const QColor kText(0xe4, 0xe4, 0xe4);
inline const QColor kMuted(0x8c, 0x8c, 0x8c);
inline const QColor kAccent(0x7f, 0xff, 0xd2);
inline const QColor kOnAccent(0x0c, 0x2c, 0x22);
inline const QColor kVideo(0x53, 0x8d, 0x77);      // handles of video values
inline const QColor kAudio(0x90, 0x55, 0x70);      // handles of sound values
inline const QColor kVideoHead(0x2c, 0x55, 0x47);  // Transform, effects
inline const QColor kAudioHead(0x59, 0x42, 0x4f);  // sound effects

inline constexpr int kRowHeight = 23, kLabelWidth = 84, kHandle = 5;

// The interface font; `scale` 1 is the normal size.
QFont font(double scale = 1, bool bold = false);
// Font, palette and style for the application.
void apply(QApplication& app);
// A filled triangle, for opened (down) and closed (right) sections.
void triangle(QPainter& painter, const QRectF& box, bool open, const QColor& color);
// Small pictures, drawn so that they look the same with every font.
enum class Icon { Cross, Back, Pause, Play, Previous, Next, Restart, Search };
void drawIcon(QPainter& painter, const QRectF& box, Icon icon, const QColor& color, double size = 10);
QIcon icon(Icon icon, const QColor& color = kText, const QColor& on = kOnAccent, double size = 10);
// A waveform of peaks (0..255) around the middle of the box.
void drawWave(QPainter& painter, const QRectF& box, const QByteArray& peaks, const QColor& color);
// Marks a slider as one for sound: its handle is pink.
void markAudio(QWidget* slider);

class Style : public QProxyStyle {
  Q_OBJECT
 public:
  Style();
  void polish(QWidget* widget) override;
  using QProxyStyle::polish;
  int pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const override;
  int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const override;
  QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size, const QWidget* widget) const override;
  QRect subControlRect(ComplexControl control, const QStyleOptionComplex* option, SubControl sub, const QWidget* widget) const override;
  QRect subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget) const override;
  void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget) const override;
  void drawControl(ControlElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget) const override;
  void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* painter, const QWidget* widget) const override;
};

}  // namespace prism::ui::theme
