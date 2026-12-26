#include "workspace.h"

#include <QApplication>
#include <QComboBox>
#include <QCursor>
#include <QHBoxLayout>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "effect_browser.h"
#include "files_panel.h"
#include "frame_monitor.h"
#include "param_control.h"
#include "rows.h"
#include "texture_monitor.h"
#include "theme.h"

namespace prism::ui {

namespace {
double num(const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }
bool flag(const json::Value* v) { return v && v->isBool() && v->asBool(); }

void fill(QWidget* widget, const QColor& color) {
  QPalette palette = widget->palette();
  palette.setColor(QPalette::Window, color);
  widget->setPalette(palette);
  widget->setAutoFillBackground(true);
}

// A curved arrow, to the left (undo) or the right (redo).
QIcon turnIcon(bool left) {
  QIcon out;
  for (const auto& [mode, color] : {std::pair{QIcon::Normal, theme::kText}, {QIcon::Disabled, QColor(0x50, 0x50, 0x50)}}) {
    QPixmap picture(32, 32);
    picture.setDevicePixelRatio(2);
    picture.fill(Qt::transparent);
    QPainter painter(&picture);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!left) { painter.translate(16, 0); painter.scale(-1, 1); }
    QPainterPath path;
    path.moveTo(4, 5.5);
    path.lineTo(9.5, 5.5);
    path.arcTo(QRectF(5.8, 5.5, 7.6, 7.6), 90, -180);
    path.lineTo(6.5, 13.1);
    painter.setPen(QPen(color, 2));
    painter.drawPath(path);
    QPainterPath head;
    head.moveTo(1.4, 5.5);
    head.lineTo(6, 1.6);
    head.lineTo(6, 9.4);
    head.closeSubpath();
    painter.fillPath(head, color);
    painter.end();
    out.addPixmap(picture, mode);
  }
  return out;
}
}  // namespace

// ---------------------------------------------------------------- decks

DeckBar::DeckBar(ProjectState& state, QWidget* parent) : QWidget(parent), state_(state) {
  setObjectName(QStringLiteral("deckRow"));
  setFixedHeight(24);
  fill(this, theme::kBack);
  auto* layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 2, 2, 2);
  layout->setSpacing(1);
  const auto side = [&](char letter) {
    auto* button = new QPushButton(QString(QLatin1Char(letter)), this);
    button->setFixedSize(18, 20);
    button->setFocusPolicy(Qt::NoFocus);
    button->setToolTip(tr("Takes the crossfader to %1.").arg(QLatin1Char(letter)));
    connect(button, &QPushButton::pressed, this, [this, letter] { emit sidePressed(letter, true); });
    connect(button, &QPushButton::released, this, [this, letter] { emit sidePressed(letter, false); });
    return button;
  };
  layout->addWidget(side('A'));
  crossfader_ = new QSlider(Qt::Horizontal, this);
  crossfader_->setObjectName(QStringLiteral("crossfader"));
  crossfader_->setRange(0, 1000);
  crossfader_->setFixedSize(202, 20);
  crossfader_->setProperty("wide", true);
  crossfader_->setToolTip(tr("The crossfader between the layers on bus A and bus B."));
  connect(crossfader_, &QSlider::valueChanged, this, [this](int value) { emit crossfaded(value / 1000.0); });
  layout->addWidget(crossfader_);
  layout->addWidget(side('B'));
  layout->addSpacing(1);
  for (const int step : {-1, 1}) {
    auto* button = new QToolButton(this);
    button->setIcon(theme::icon(step < 0 ? theme::Icon::Previous : theme::Icon::Next));
    button->setFixedSize(15, 20);
    button->setFocusPolicy(Qt::NoFocus);
    button->setToolTip(step < 0 ? tr("Triggers the previous column.") : tr("Triggers the next column."));
    connect(button, &QToolButton::clicked, this, [this, step] { emit columnStep(step); });
    layout->addWidget(button);
  }
  layout->addSpacing(8);
  decks_ = new QTabBar(this);
  decks_->setObjectName(QStringLiteral("deckBar"));
  decks_->setProperty("decks", true);
  decks_->setExpanding(false);
  decks_->setDrawBase(false);
  decks_->setElideMode(Qt::ElideRight);
  decks_->setFocusPolicy(Qt::NoFocus);
  decks_->setFixedHeight(20);
  decks_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(decks_, &QWidget::customContextMenuRequested, this, [this](const QPoint& at) {
    if (const int index = decks_->tabAt(at); index >= 0) emit deckMenu(decks_->tabData(index).toString(), decks_->mapToGlobal(at));
  });
  layout->addWidget(decks_);
  add_ = new QToolButton(this);
  add_->setObjectName(QStringLiteral("addDeck"));
  add_->setText(QStringLiteral("+"));
  add_->setToolTip(tr("Adds a deck."));
  add_->setFixedSize(20, 20);
  add_->setFocusPolicy(Qt::NoFocus);
  layout->addWidget(add_);
  layout->addStretch(1);
}

void DeckBar::refresh() {
  if (crossfader_->isSliderDown()) return;
  const QSignalBlocker block(crossfader_);
  crossfader_->setValue(static_cast<int>(std::lround(num(state_.project().find("crossfader"), 0.5) * 1000)));
}

void DeckBar::rebuild() {
  const QSignalBlocker block(decks_);
  while (decks_->count()) decks_->removeTab(0);
  for (const auto& [id, name] : state_.decks()) {
    const int index = decks_->addTab(QString::fromStdString(name));
    decks_->setTabData(index, QString::fromStdString(id));
    if (id == state_.selectedDeckId()) decks_->setCurrentIndex(index);
  }
}

// ---------------------------------------------------------------- transport

BeatLight::BeatLight(QWidget* parent) : QWidget(parent) {
  setFixedSize(35, 35);
  setToolTip(tr("The beat of the bar."));
}

void BeatLight::setBeat(double beat) {
  const int quarter = static_cast<int>(std::floor(beat < 0 ? 0 : std::fmod(beat, 4)));
  if (quarter == quarter_) return;
  quarter_ = quarter;
  update();
}

void BeatLight::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.fillRect(rect(), theme::kHeader);
  const QRect box(8, 8, 18, 18);
  painter.fillRect(box, theme::kVideo);
  // Round the square: top left, top right, bottom right, bottom left.
  const QPoint corners[] = {{0, 0}, {9, 0}, {9, 9}, {0, 9}};
  painter.fillRect(QRect(box.topLeft() + corners[quarter_], QSize(9, 9)), theme::kAccent);
}

TransportBar::TransportBar(ProjectState& state, std::function<double()> now, QWidget* parent) : QWidget(parent), state_(state), now_(std::move(now)) {
  setObjectName(QStringLiteral("transportBar"));
  setFixedHeight(37);
  fill(this, theme::kBack);
  auto* layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 2);
  layout->setSpacing(2);
  light_ = new BeatLight(this);
  layout->addWidget(light_);

  auto* tempoBox = new QWidget(this);
  fill(tempoBox, theme::kHeader);
  tempoBox->setFixedWidth(95);
  auto* tempoLine = new QHBoxLayout(tempoBox);
  tempoLine->setContentsMargins(10, 0, 4, 0);
  tempoLine->setSpacing(4);
  tempoLine->addWidget(new QLabel(QStringLiteral("BPM"), tempoBox));
  bpm_ = new ValueBox(tempoBox);
  bpm_->setObjectName(QStringLiteral("bpm"));
  bpm_->setRange(20, 300);
  bpm_->setDecimals(2);
  bpm_->setKeyboardTracking(false);
  bpm_->setToolTip(tr("The tempo, in beats per minute."));
  connect(bpm_, &QDoubleSpinBox::valueChanged, this, [this](double value) { setTempo(value); });
  tempoLine->addWidget(bpm_, 1);
  layout->addWidget(tempoBox);

  const auto change = [this](const QString& label, const QString& tip, std::function<double(double)> apply) {
    connect(button(label, tip, ""), &QPushButton::clicked, this, [this, apply] { setTempo(apply(tempo())); });
  };
  change(QStringLiteral("-"), tr("Slows the tempo by 1."), [](double bpm) { return bpm - 1; });
  change(QStringLiteral("+"), tr("Raises the tempo by 1."), [](double bpm) { return bpm + 1; });
  for (const auto& [label, tip, factor] : {std::tuple{QStringLiteral("-|"), tr("Slower while held, to fall back into the beat."), 0.94}, {QStringLiteral("|+"), tr("Faster while held, to catch up with the beat."), 1.06}}) {
    QPushButton* nudge = button(label, tip, "");
    connect(nudge, &QPushButton::pressed, this, [this, factor = factor] { nudged_ = tempo(); state_.setCompositionValue("bpm", std::clamp(nudged_ * factor, 20.0, 300.0)); state_.amendHistory(); });
    connect(nudge, &QPushButton::released, this, [this] { if (nudged_ > 0) { state_.setCompositionValue("bpm", nudged_); state_.amendHistory(); } nudged_ = 0; });
  }
  change(QStringLiteral("/2"), tr("Half the tempo."), [](double bpm) { return bpm / 2; });
  change(QStringLiteral("*2"), tr("Twice the tempo."), [](double bpm) { return bpm * 2; });
  connect(button(tr("TAP"), tr("Tap along with the music to set the tempo."), "tap"), &QPushButton::pressed, this, [this] { tap(now_()); });
  connect(button(tr("RESYNC"), tr("Starts the bar now."), "resync"), &QPushButton::pressed, this, [this] { state_.resync(now_()); });
  link_ = button(tr("LINK"), tr("Ableton Link: shares tempo and beat with other programs on the network. Right-click for options."), "link");
  link_->setCheckable(true);
  link_->setFixedWidth(64);
  link_->setContextMenuPolicy(Qt::CustomContextMenu);
  link_->hide();
  pause_ = button(tr("PAUSE"), tr("Holds every clip where it is."), "pause");
  pause_->setCheckable(true);
  connect(pause_, &QPushButton::clicked, this, [this](bool on) { state_.setPaused(on); });
  undo_ = button({}, tr("Takes back the last change."), "undo");
  undo_->setIcon(turnIcon(true));
  connect(undo_, &QPushButton::clicked, this, [this] { state_.undo(); });
  redo_ = button({}, tr("Makes the change again."), "redo");
  redo_->setIcon(turnIcon(false));
  connect(redo_, &QPushButton::clicked, this, [this] { state_.redo(); });

  auto* space = new QWidget(this);
  fill(space, QColor(0x29, 0x29, 0x29));
  auto* spaceLine = new QHBoxLayout(space);
  spaceLine->setContentsMargins(10, 0, 10, 0);
  spaceLine->addStretch(1);
  auto* snapLabel = new QLabel(tr("Beat snap"), space);
  spaceLine->addWidget(snapLabel);
  snap_ = new QComboBox(space);
  snap_->setObjectName(QStringLiteral("quantize"));
  snap_->setFixedWidth(90);
  snap_->setToolTip(tr("When a triggered clip starts: at once, or on the next beat or bar."));
  for (const auto& [value, label] : {std::pair{0.0, tr("Immediate")}, {0.25, tr("1/4 beat")}, {1.0, tr("1 beat")}, {4.0, tr("1 bar")}, {8.0, tr("2 bars")}}) snap_->addItem(label, value);
  connect(snap_, &QComboBox::activated, this, [this] { state_.setCompositionValue("quantize", snap_->currentData().toDouble()); });
  spaceLine->addWidget(snap_);
  layout->addWidget(space, 1);

  blackout_ = button(tr("BLACKOUT"), tr("Shows black on every output."), "blackout");
  blackout_->setCheckable(true);
  connect(blackout_, &QPushButton::clicked, this, [this](bool on) { state_.setCompositionValue("blackout", on); });
  output_ = button(tr("OUTPUT"), tr("Where the composition goes: displays, slices and other programs."), "output");
  record_ = button(QStringLiteral("● ") + tr("RECORD"), tr("Records the composition to a file."), "record");
  record_->setCheckable(true);
  refresh();
}

QPushButton* TransportBar::button(const QString& label, const QString& tip, const char* name) {
  auto* out = new QPushButton(label, this);
  out->setObjectName(QLatin1String(name));
  out->setProperty("bar", true);
  out->setToolTip(tip);
  out->setAutoDefault(false);
  out->setFocusPolicy(Qt::NoFocus);
  out->setFixedHeight(35);
  out->setFixedWidth(label.size() <= 2 ? 34 : fontMetrics().horizontalAdvance(label) + 36);
  layout()->addWidget(out);
  return out;
}

double TransportBar::tempo() const { return num(state_.project().find("bpm"), 120); }

void TransportBar::setTempo(double bpm) {
  bpm = std::clamp(bpm, 20.0, 300.0);
  if (std::abs(bpm - tempo()) > 1e-9) state_.setOwnerProperty("", "composition", "bpm", bpm);
  refresh();
}

void TransportBar::tap(double at) {
  if (!taps_.empty() && at - taps_.back() > 2.5) taps_.clear();
  taps_.push_back(at);
  if (taps_.size() > 8) taps_.erase(taps_.begin());
  if (taps_.size() < 2) return;
  const double beat = (taps_.back() - taps_.front()) / static_cast<double>(taps_.size() - 1);
  if (beat > 0.05) setTempo(std::round(6000 / beat) / 100);
}

void TransportBar::refresh() {
  const json::Value& project = state_.project();
  if (!project.isObject()) return;
  if (!bpm_->hasFocus()) { const QSignalBlocker block(bpm_); bpm_->setValue(nudged_ > 0 ? nudged_ : tempo()); }
  pause_->setChecked(flag(project.find("paused")));
  blackout_->setChecked(flag(project.find("blackout")));
  undo_->setEnabled(state_.canUndo());
  redo_->setEnabled(state_.canRedo());
  const QSignalBlocker block(snap_);
  snap_->setCurrentIndex(std::max(0, snap_->findData(num(project.find("quantize"), 0))));
}

// ---------------------------------------------------------------- monitors

PreviewView::PreviewView(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("preview"));
  setMinimumSize(160, 60);
  setAttribute(Qt::WA_OpaquePaintEvent);
}

QImage PreviewView::picture() const { return texture_ ? (texture_->framesShown() > cleared_ ? texture_->grabFramebuffer() : QImage()) : picture_; }

TextureMonitor* PreviewView::enableTextures() {
  if (texture_) return texture_;
  picture_ = {};
  texture_ = new TextureMonitor(this);
  texture_->setGeometry(box());
  texture_->show();
  return texture_;
}

void PreviewView::disableTextures() {
  delete texture_;
  texture_ = nullptr;
  update();
}

void PreviewView::clear() {
  if (texture_) cleared_ = texture_->framesShown();
  else setPicture({});
}

QRect PreviewView::box() const {
  const QSize frame = (picture_.isNull() ? shape_ : picture_.size()).scaled(size(), Qt::KeepAspectRatio);
  return QRect(QPoint((width() - frame.width()) / 2, 0), frame);
}

QSize PreviewView::pictureSize() const { return box().size() * devicePixelRatioF(); }

void PreviewView::setShape(const QSize& composition) {
  if (composition.isEmpty() || composition == shape_) return;
  shape_ = composition;
  if (texture_) texture_->setGeometry(box());
  update();
}

void PreviewView::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  if (texture_) texture_->setGeometry(box());
}

void PreviewView::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.fillRect(rect(), theme::kPanel);
  if (texture_ && texture_->framesShown()) return;  // covered
  const QRect box = this->box();
  // The checkerboard shows where the clip is transparent.
  painter.setClipRect(box);
  painter.fillRect(box, Qt::black);
  for (int y = 0; y * 8 < box.height(); ++y)
    for (int x = y % 2; x * 8 < box.width(); x += 2) painter.fillRect(QRect(box.x() + x * 8, box.y() + y * 8, 8, 8), QColor(0x36, 0x36, 0x36));
  if (picture_.isNull()) return;
  painter.setRenderHint(QPainter::SmoothPixmapTransform);
  painter.drawImage(box, picture_);
}

MonitorPanel::MonitorPanel(FrameMonitor* program, QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("monitorPanel"));
  setMinimumWidth(240);
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  auto* tab = new QTabBar(this);
  tab->setExpanding(true);
  tab->setDrawBase(false);
  tab->setFixedHeight(21);
  tab->setFocusPolicy(Qt::NoFocus);
  tab->addTab(tr("Output Monitor"));
  layout->addWidget(tab);
  split_ = new QSplitter(Qt::Vertical, this);
  split_->setObjectName(QStringLiteral("monitorSplitter"));
  split_->setChildrenCollapsible(false);
  layout->addWidget(split_, 1);

  const auto half = [this](const QString& title, QLabel** name) {
    auto* out = new QWidget(split_);
    fill(out, theme::kPanel);
    auto* column = new QVBoxLayout(out);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    auto* line = new QHBoxLayout;
    line->setContentsMargins(8, 0, 4, 0);
    auto* label = new QLabel(title, out);
    label->setFont(theme::font(1.08));
    label->setFixedHeight(20);
    if (name) *name = label;
    line->addWidget(label, 1);
    column->addLayout(line);
    split_->addWidget(out);
    return std::pair{column, line};
  };
  auto [programColumn, programLine] = half(tr("Output Monitor"), nullptr);
  menu_ = new QToolButton(this);
  menu_->setAutoRaise(true);
  menu_->setIcon(gearIcon(theme::kText));
  menu_->setIconSize({12, 12});
  menu_->setFixedSize(22, 18);
  menu_->setPopupMode(QToolButton::InstantPopup);
  programLine->addWidget(menu_);
  programColumn->addWidget(program, 1);
  program->setMinimumSize(160, 60);
  auto [previewColumn, previewLine] = half(tr("Preview Monitor"), &previewName_);
  (void)previewLine;
  preview_ = new PreviewView(this);
  previewColumn->addWidget(preview_, 1);
  split_->setStretchFactor(0, 1);
  split_->setStretchFactor(1, 1);
  split_->setSizes({1000, 1000});
}

void MonitorPanel::setPreviewName(const QString& name) { previewName_->setText(name.isEmpty() ? tr("Preview Monitor") : tr("Preview Monitor - %1").arg(name)); }

// ---------------------------------------------------------------- browser

BrowserPanel::BrowserPanel(FilesPanel* files, QWidget* controls, QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("browserPanel"));
  setMinimumWidth(205);
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(1);
  tabs_ = new QTabBar(this);
  tabs_->setObjectName(QStringLiteral("browserTabs"));
  tabs_->setExpanding(true);
  tabs_->setUsesScrollButtons(false);
  tabs_->setDrawBase(false);
  tabs_->setFixedHeight(21);
  tabs_->setFocusPolicy(Qt::NoFocus);
  for (const QString& name : {tr("Files"), tr("Effects"), tr("Sources"), tr("Control")}) tabs_->addTab(name);
  layout->addWidget(tabs_);
  pages_ = new QStackedWidget(this);
  layout->addWidget(pages_, 1);
  pages_->addWidget(files);

  // Effects: video and audio behind a switch.
  auto* effects = new QWidget(pages_);
  auto* effectsLayout = new QVBoxLayout(effects);
  effectsLayout->setContentsMargins(0, 0, 0, 0);
  effectsLayout->setSpacing(1);
  auto* switcher = new QWidget(effects);
  fill(switcher, theme::kRow);
  switcher->setFixedHeight(33);
  auto* switchLine = new QHBoxLayout(switcher);
  switchLine->setContentsMargins(0, 0, 0, 0);
  switchLine->setSpacing(0);
  switchLine->addStretch(1);
  for (auto [button, label] : {std::pair{&videoKind_, tr("Video")}, {&audioKind_, tr("Audio")}}) {
    *button = new QPushButton(label, switcher);
    (*button)->setCheckable(true);
    (*button)->setAutoExclusive(true);
    (*button)->setFocusPolicy(Qt::NoFocus);
    (*button)->setFixedSize(100, 17);
    switchLine->addWidget(*button);
  }
  switchLine->addStretch(1);
  effectsLayout->addWidget(switcher);
  kinds_ = new QStackedWidget(effects);
  video_ = new EffectBrowser(kinds_, logic::Registry::Kind::Effect, true);
  audio_ = new EffectBrowser(kinds_, logic::Registry::Kind::AudioEffect, true);
  kinds_->addWidget(video_);
  kinds_->addWidget(audio_);
  effectsLayout->addWidget(kinds_, 1);
  videoKind_->setChecked(true);
  connect(videoKind_, &QPushButton::toggled, this, [this](bool on) { kinds_->setCurrentIndex(on ? 0 : 1); });
  pages_->addWidget(effects);
  sources_ = new EffectBrowser(pages_, logic::Registry::Kind::Source, true);
  pages_->addWidget(sources_);
  pages_->addWidget(controls);
  connect(tabs_, &QTabBar::currentChanged, pages_, &QStackedWidget::setCurrentIndex);
  tabs_->setCurrentIndex(Effects);

  help_ = new QWidget(this);
  help_->setFixedHeight(96);
  fill(help_, theme::kPanel);
  auto* helpLayout = new QVBoxLayout(help_);
  helpLayout->setContentsMargins(0, 0, 0, 0);
  helpLayout->setSpacing(0);
  auto* head = new QWidget(help_);
  fill(head, theme::kHeader);
  head->setFixedHeight(21);
  auto* headLine = new QHBoxLayout(head);
  headLine->setContentsMargins(7, 0, 3, 0);
  helpTitle_ = new QLabel(tr("Help"), head);
  headLine->addWidget(helpTitle_, 1);
  auto* close = new QToolButton(head);
  close->setAutoRaise(true);
  close->setIcon(theme::icon(theme::Icon::Cross));
  close->setToolTip(tr("Hides this box. View > Help brings it back."));
  connect(close, &QToolButton::clicked, this, [this] { setHelpVisible(false); emit helpClosed(); });
  headLine->addWidget(close);
  helpLayout->addWidget(head);
  helpText_ = new QLabel(tr("Point at something to see what it does."), help_);
  helpText_->setWordWrap(true);
  helpText_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
  helpText_->setMargin(7);
  helpText_->setFont(theme::font(0.9));
  helpLayout->addWidget(helpText_, 1);
  layout->addWidget(help_);

  hover_.setInterval(150);
  connect(&hover_, &QTimer::timeout, this, [this] {
    if (!isActiveWindow() || !help_->isVisible()) return;
    for (QWidget* at = QApplication::widgetAt(QCursor::pos()); at && at->window() == window(); at = at->parentWidget()) {
      if (at->toolTip().isEmpty()) continue;
      const auto* button = qobject_cast<QAbstractButton*>(at);
      explain(button && button->text().size() > 2 ? button->text() : QString(), at->toolTip());
      return;
    }
  });
  hover_.start();
}

void BrowserPanel::showEffects(bool audio) {
  (audio ? audioKind_ : videoKind_)->setChecked(true);
  kinds_->setCurrentIndex(audio ? 1 : 0);
  showTab(Effects);
}

void BrowserPanel::setHelpVisible(bool visible) { help_->setVisible(visible); }

void BrowserPanel::explain(const QString& title, const QString& text) {
  if (text.isEmpty()) return;
  helpTitle_->setText(title.isEmpty() ? tr("Help") : title);
  helpText_->setText(text);
}

}  // namespace prism::ui
