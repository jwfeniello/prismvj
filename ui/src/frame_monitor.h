// A live monitor, letterboxed: frames through shared GPU textures (a
// TextureMonitor child) or, as the fallback, the newest frame the engine wrote
// to its CPU frame ring (docs/engine-protocol.md, "Monitor frames").
#pragma once

#include <QImage>
#include <QTimer>
#include <QWidget>

#include <cstdint>
#include <memory>
#include <vector>

namespace prism::platform { class SharedMemory; }

namespace prism::ui {

class TextureMonitor;

class FrameMonitor : public QWidget {
  Q_OBJECT

 public:
  explicit FrameMonitor(const QString& title, QWidget* parent = nullptr);
  ~FrameMonitor() override;

  // Opens the ring `name` (the engine's --frames) and starts polling it.
  bool open(const QString& name, QString* error);
  void close();

  // Shared textures instead of the ring: creates the child that shows them.
  // Call before the window is first shown, so Qt sets the window up for its RHI.
  TextureMonitor* enableTextures();
  void disableTextures();
  TextureMonitor* textures() const { return texture_; }
  // The frame shown (read back from the GPU in texture mode).
  QImage image() const;
  std::uint64_t framesShown() const;

 signals:
  void frameShown();

 protected:
  void paintEvent(QPaintEvent* event) override;
  QSize sizeHint() const override { return {480, 270}; }
  void resizeEvent(QResizeEvent* event) override;

 private:
  void poll();
  QString title_;
  std::unique_ptr<platform::SharedMemory> memory_;
  std::vector<std::uint8_t> buffer_;
  QImage image_;
  QTimer timer_;
  std::uint64_t lastFrame_ = 0, shown_ = 0;
  TextureMonitor* texture_ = nullptr;
  QSize placed_;  // the size of the frames it is placed for
  void placeTexture();
};

}  // namespace prism::ui
