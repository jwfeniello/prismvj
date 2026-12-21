// Output windows on the computer's displays (docs/cpp-port-plan.md, milestone
// 1F), after the Electron app's output/windows.js and the window rules of its main.cjs.
// One thread owns every window and pumps its messages; it never waits for the
// engine, so presenting into a window from the render thread cannot deadlock.
//
// An output covers its display, above the taskbar, when that display exists
// and is not the only one; otherwise it is an ordinary window, so the editor
// is never hidden on a single screen. Showing it never takes the focus. A
// display that goes away hides its output until it returns. Escape or the
// close button closes an output. Windows only for now.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "gpu/device.h"

namespace prism::output {

struct Display {
  std::string id, label;  // id: the monitor's device path, stable across restarts
  int x = 0, y = 0, width = 0, height = 0;  // physical pixels
  double refreshRate = 0, scale = 1;
  bool primary = false;
};
std::vector<Display> listDisplays();

struct WindowRequest {
  std::string screenId, title, displayId;
  int width = 1280, height = 720;  // the screen's size, for a window that is not full screen
  bool operator==(const WindowRequest&) const = default;
};
struct WindowState {
  void* window = nullptr;     // HWND
  int width = 0, height = 0;  // client area, physical pixels
  bool fullscreen = false, visible = false;
};
// Where an output goes: over its display, or the client rectangle of an
// ordinary window; hidden when its display was there before and is gone.
struct Placement {
  int x = 0, y = 0, width = 0, height = 0;
  bool fullscreen = false, hidden = false;
};
Placement placeWindow(const WindowRequest& request, const std::vector<Display>& displays, bool seenBefore);

class DisplayWindows {
 public:
  // hidden: windows exist but are never shown (tests, automated runs).
  // onDisplaysChanged runs on the window thread.
  DisplayWindows(bool hidden, std::function<void()> onDisplaysChanged);
  ~DisplayWindows();

  // Opens or moves a screen's window; returns at once.
  void place(const WindowRequest& request);
  void close(const std::string& screenId);
  // The window once it exists.
  std::optional<WindowState> state(const std::string& screenId) const;
  // Screens the user closed since the last call.
  std::vector<std::string> takeClosed();
  // As if the user pressed Escape in the window (tests).
  void pressEscape(const std::string& screenId);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Presents pictures into one window through a flip-model swap chain, fitted
// with black bars. Render thread only.
class WindowPresenter {
 public:
  WindowPresenter(gpu::Device& device, void* window);
  ~WindowPresenter();
  // Draws `picture` into a client area of width x height and presents it
  // without ever waiting: for the display, or for the desktop while another
  // program keeps the GPU busy. False when the desktop still has the pictures
  // before this one, which is then not shown.
  bool present(const gpu::Texture& picture, int width, int height);
  // What the window shows, top row first.
  const gpu::Texture* shown() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prism::output
