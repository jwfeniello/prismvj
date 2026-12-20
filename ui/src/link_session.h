// Ableton Link: tempo, beat and start/stop shared with other programs on the
// network (native/link/vendor, GPL-2.0-or-later). Built with
// PRISM_HAS_LINK when the library is there; without it available() is false.
#pragma once

#include <memory>

namespace prism::ui {

struct LinkState {
  bool enabled = false, playing = false;
  int peers = 0;
  double tempo = 120, beat = 0;
};

class LinkSession {
 public:
  virtual ~LinkSession() = default;
  virtual bool available() const = 0;
  // Off until asked: only then does it talk to the network.
  virtual void enable(bool on) = 0;
  virtual void syncStartStop(bool on) = 0;
  virtual LinkState state(double quantum) = 0;
  virtual void setTempo(double bpm) = 0;

  static std::unique_ptr<LinkSession> create();
};

}  // namespace prism::ui
