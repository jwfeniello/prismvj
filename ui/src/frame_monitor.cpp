#include "frame_monitor.h"

#include <QPainter>

#include "texture_monitor.h"

#include "platform/shared_memory.h"
// Qt defines `slots` as a keyword; the ring layout has a field of that name.
#pragma push_macro("slots")
#undef slots
#include "status/frame_ring_layout.h"
#pragma pop_macro("slots")

namespace prism::ui {

namespace {
constexpr std::size_t kMaxPixels = 1920 * 1080;  // the engine's default --frames slot size
}

FrameMonitor::FrameMonitor(const QString& title, QWidget* parent) : QWidget(parent), title_(title) {
  setObjectName(QStringLiteral("monitor"));
  setMinimumSize(160, 90);
  setAttribute(Qt::WA_OpaquePaintEvent);
  timer_.setInterval(16);
  connect(&timer_, &QTimer::timeout, this, &FrameMonitor::poll);
}

FrameMonitor::~FrameMonitor() { close(); }

bool FrameMonitor::open(const QString& name, QString* error) {
  close();
  try {
    memory_ = std::make_unique<platform::SharedMemory>(platform::SharedMemory::open(name.toStdString(), ring::regionSize(kMaxPixels)));
  } catch (const std::exception& problem) {
    if (error) *error = QString::fromUtf8(problem.what());
    return false;
  }
  if (ring::get<std::uint32_t>(memory_->data(), ring::offset::magic) != ring::kMagic) {
    if (error) *error = QStringLiteral("The frame ring has an unknown layout.");
    memory_.reset();
    return false;
  }
  buffer_.resize(kMaxPixels * 4);
  timer_.start();
  return true;
}

void FrameMonitor::close() {
  timer_.stop();
  memory_.reset();
  lastFrame_ = 0;
}

TextureMonitor* FrameMonitor::enableTextures() {
  if (texture_) return texture_;
  close();
  texture_ = new TextureMonitor(this);
  connect(texture_, &TextureMonitor::frameShown, this, [this] {
    placeTexture();
    update();
    emit frameShown();
  });
  placeTexture();
  texture_->show();
  return texture_;
}

void FrameMonitor::disableTextures() {
  delete texture_;
  texture_ = nullptr;
  update();
}

QImage FrameMonitor::image() const { return texture_ ? (texture_->framesShown() ? texture_->grabFramebuffer() : QImage()) : image_; }

std::uint64_t FrameMonitor::framesShown() const { return texture_ ? texture_->framesShown() : shown_; }

void FrameMonitor::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  placeTexture();
}

void FrameMonitor::placeTexture() {
  if (!texture_) return;
  const QSize frame = texture_->frameSize().isEmpty() ? QSize(16, 9) : texture_->frameSize();
  const QSize scaled = frame.scaled(size(), Qt::KeepAspectRatio);
  texture_->setGeometry(QRect(QPoint((width() - scaled.width()) / 2, (height() - scaled.height()) / 2), scaled));
  // Always visible: a hidden QRhiWidget never renders its first frame.
  texture_->setVisible(true);
}

void FrameMonitor::poll() {
  if (!memory_) return;
  ring::Snapshot snapshot;
  if (!ring::readNewest(memory_->data(), buffer_.data(), buffer_.size(), snapshot) || snapshot.frame == lastFrame_) return;
  lastFrame_ = snapshot.frame;
  // Rows arrive bottom row first and premultiplied.
  QImage frame(buffer_.data(), static_cast<int>(snapshot.width), static_cast<int>(snapshot.height), static_cast<qsizetype>(snapshot.width) * 4,
               QImage::Format_RGBA8888_Premultiplied);
  image_ = frame.flipped(Qt::Vertical);
  ++shown_;
  update();
  emit frameShown();
}

void FrameMonitor::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.fillRect(rect(), QColor(12, 12, 14));
  if (texture_ && texture_->framesShown()) return;  // the child shows the frame
  if (image_.isNull()) {
    painter.setPen(QColor(120, 120, 130));
    painter.drawText(rect(), Qt::AlignCenter, title_ + QStringLiteral("\nNo signal"));
    return;
  }
  const QSize scaled = image_.size().scaled(size(), Qt::KeepAspectRatio);
  const QRect target(QPoint((width() - scaled.width()) / 2, (height() - scaled.height()) / 2), scaled);
  painter.setRenderHint(QPainter::SmoothPixmapTransform);
  painter.drawImage(target, image_);
  painter.setPen(QColor(200, 200, 210));
  painter.drawText(rect().adjusted(8, 6, -8, -6), Qt::AlignLeft | Qt::AlignTop, title_);
}

}  // namespace prism::ui
