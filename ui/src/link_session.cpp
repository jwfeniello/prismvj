// No Qt headers here: their slots and emit macros collide with the library.
#include "link_session.h"

#ifdef PRISM_HAS_LINK
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <ableton/Link.hpp>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif

#include <algorithm>

namespace prism::ui {

namespace {

#ifdef PRISM_HAS_LINK
class Session final : public LinkSession {
 public:
  bool available() const override { return true; }
  void enable(bool on) override { if (on || link_) link().enable(on); }
  void syncStartStop(bool on) override { if (on || link_) link().enableStartStopSync(on); }
  LinkState state(double quantum) override {
    if (!link_) return {};
    const auto now = link().clock().micros();
    const auto session = link().captureAppSessionState();
    return {link().isEnabled(), session.isPlaying(), static_cast<int>(link().numPeers()), session.tempo(), session.beatAtTime(now, std::max(1.0, quantum))};
  }
  void setTempo(double bpm) override {
    if (!link_) return;
    auto session = link().captureAppSessionState();
    session.setTempo(std::clamp(bpm, 20.0, 999.0), link().clock().micros());
    link().commitAppSessionState(session);
  }
  ~Session() override { if (link_) link_->enable(false); }

 private:
  ableton::Link& link() {
    if (!link_) link_ = std::make_unique<ableton::Link>(120.0);
    return *link_;
  }
  std::unique_ptr<ableton::Link> link_;
};
#else
class Session final : public LinkSession {
 public:
  bool available() const override { return false; }
  void enable(bool) override {}
  void syncStartStop(bool) override {}
  LinkState state(double) override { return {}; }
  void setTempo(double) override {}
};
#endif

}  // namespace

std::unique_ptr<LinkSession> LinkSession::create() { return std::make_unique<Session>(); }

}  // namespace prism::ui
