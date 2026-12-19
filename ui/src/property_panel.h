// Everything else an owner (composition, group, layer or clip) can be set to,
// what the inspector of src/app.js shows beyond effects and sound: a clip's
// playback, launch settings, picture and generator parameters; a layer's
// mixing and transition; a group's mixing; the composition's size, crossfader
// and tempo; the transform of each; and its dashboard dials. Number
// parameters come from the model's parameter tables and can be animated.
#pragma once

#include <QTimer>
#include <QWidget>

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "project_state.h"

class QFormLayout;
class QSlider;
class QVBoxLayout;

namespace prism::ui {

class PropertyPanel : public QWidget {
  Q_OBJECT
 public:
  using Owner = std::function<std::optional<std::string>()>;
  // scope: "composition", "group", "layer" or "clip"; owner: its patch path.
  PropertyPanel(ProjectState& state, const std::string& scope, Owner owner, QWidget* parent = nullptr);
  // Shows the owner's values, with new controls when it is another owner or
  // needs other ones.
  void refresh();
  // Opens or closes a section ("playback", "transform", ...).
  void setSectionOpen(const std::string& key, bool open);
  // Asks for live.sources (cameras, displays, Spout and NDI senders).
  std::function<void(std::function<void(const json::Value&)>)> findLiveSources;
  double timecodeFps = 25;  // how offsets are written

 signals:
  void problem(const QString& message);
  void relinkRequested(const QString& clipId);
  void snapshotRequested(const QString& clipId);
  void crossfaderButton(char side, bool down);

 private:
  using Choices = std::vector<std::pair<json::Value, QString>>;
  struct Section { QString title; std::string key; bool open; };
  QString signature(const json::Value* owner) const;
  void rebuild(const json::Value& owner);
  void set(const std::string& key, const json::Value& value);
  // Rows of the section being filled.
  void section(const QString& title, const std::string& key, bool open);
  void row(const QString& label, QWidget* control);
  void number(const std::string& key, const QString& label = {}, double unit = 1, const QString& suffix = {}, int decimals = -1);
  void toggle(const std::string& key, const QString& label, bool fallback = false);
  void choice(const std::string& key, const QString& label, const Choices& choices, const json::Value& fallback);
  void blend(const std::string& key, const QString& label, bool transitions = false);
  void dimensions(bool flags);  // width and height overrides
  void transform(bool position);
  void dashboard();
  void clipPlayback(const json::Value& clip);
  void clipSource(const json::Value& clip);
  void updatePlayhead();
  QWidget* liveDevice(const std::string& kind, const std::string& key);

  ProjectState& state_;
  const std::string scope_;
  Owner owner_;
  std::string path_;
  QString shown_;
  QVBoxLayout* layout_;
  QWidget* body_ = nullptr;
  QVBoxLayout* bodyLayout_ = nullptr;
  QFormLayout* form_ = nullptr;
  QSlider* playhead_ = nullptr;
  QTimer timer_;
  // Show the owner's current values in the controls.
  std::vector<std::function<void(const json::Value&)>> updates_;
};

}  // namespace prism::ui
