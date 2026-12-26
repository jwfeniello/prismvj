// The live monitor through shared textures (docs/engine-protocol.md, "Monitor
// frames"): the engine publishes each frame into a ring of D3D11 textures and
// duplicates its NT handle into this process (monitor.frame events); this
// widget opens the handle on Qt's own D3D11 device, copies the texture into
// its colour buffer and gives the slot back (monitor.release). Windows only.
#pragma once

#include <QRhiWidget>

class QRhiTexture;

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "protocol/json.h"

namespace prism::ui {

class TextureMonitor : public QRhiWidget {
  Q_OBJECT

 public:
  explicit TextureMonitor(QWidget* parent = nullptr);
  ~TextureMonitor() override;

  // A monitor.frame body: { slot, handle: "0x...", width, height }.
  // Shown at once, or with `later` whenever the window is next drawn.
  void present(const json::Value& frame, bool later = false);
  // Gives a slot back to the engine (monitor.release).
  std::function<void(int slot)> release;

  bool waiting() const { return pending_.has_value(); }
  std::uint64_t framesShown() const { return shown_; }
  QSize frameSize() const { return size_; }
  // False when Qt's RHI is not Direct3D 11 here (another platform or backend).
  bool usable() const { return usable_; }

 signals:
  void frameShown();

 protected:
  void initialize(QRhiCommandBuffer* cb) override;
  void render(QRhiCommandBuffer* cb) override;
  void releaseResources() override;

 private:
  struct Pending { std::uint64_t handle = 0; int slot = -1; QSize size; };
  void drop(const Pending& frame);
  // QRhi's D3D11 backend runs a frame's commands when the frame ends, so the
  // opened texture and its slot stay held until the next render (or teardown).
  struct Held { void* texture = nullptr; std::unique_ptr<QRhiTexture> wrapper; Pending frame; };
  void releaseHeld();
  std::optional<Pending> pending_;
  Held held_;
  QSize size_;
  std::uint64_t shown_ = 0;
  bool usable_ = true;
};

}  // namespace prism::ui
