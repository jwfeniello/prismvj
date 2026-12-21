// The project the UI edits and the transport that plays it, both from the
// stage 2 C++ ports (engine/src/logic). The engine gets the project with
// project.load and one transport.frame per UI frame.
#pragma once

#include <QObject>
#include <QTimer>
#include <QString>

#include <map>
#include <string>
#include <vector>

#include "logic/animation.h"
#include "logic/shortcuts.h"
#include "logic/transport.h"
#include "protocol/json.h"

namespace prism::ui {

class ProjectState : public QObject {
  Q_OBJECT

 public:
  explicit ProjectState(QObject* parent = nullptr);

  // Loads the effect catalog (needed before projects are created or validated).
  static bool loadCatalog(const QString& path, QString* error);

  // Undo and redo: whole-project snapshots, as in the Electron app. A drag is
  // one step (edits settle for a moment first), a structural edit its own.
  // What plays and which deck shows are not part of it.
  bool canUndo() const { return !undo_.empty() || historyTimer_.isActive(); }
  bool canRedo() const { return !redo_.empty(); }
  void undo() { step(undo_, redo_); }
  void redo() { step(redo_, undo_); }
  void commitHistory();
  // What just changed is no step of its own (MIDI clock, a file's length).
  void amendHistory();
  // Edited since it was loaded or saved.
  bool dirty() const { return dirty_; }
  void setDirty(bool dirty);

  // A new default project, or a validated copy of `input` (throws on a bad project).
  void reset();
  void load(const json::Value& input);
  json::Value serialized() const;  // serializeProject

  const json::Value& project() const { return project_; }
  std::string selectedDeckId() const;
  int columns() const;
  // Layers from the top of the clip bank down, as the screen shows them.
  std::vector<const json::Value*> layersTopDown() const;
  const json::Value* layer(const std::string& id) const;
  // The clip a slot shows: a persistent one of any deck, else the deck's own.
  const json::Value* clipAt(const json::Value& layer, int column) const;
  // The deck's own clip a persistent one covers there, or null.
  const json::Value* coveredAt(const json::Value& layer, int column) const;
  // The deck a clip of the layer is in ("" if none).
  std::string deckOf(const std::string& layerId, const std::string& clipId) const;

  // inputId: who holds it, for clips that play while held (release()).
  // destination: the layer selected before, for clips that play there.
  void trigger(const std::string& layerId, const std::string& clipId, double now, const std::string& inputId = {}, const std::string& destination = {});
  void release(const std::string& layerId, const std::string& clipId, const std::string& inputId);
  // A column of the clip bank, without the layers, groups and clips that ignore it.
  void triggerColumn(int column, double now, const std::string& inputId = {});
  void releaseColumn(int column, const std::string& inputId);
  // Playing clips in SMPTE transport go where the timecode is (followTimecode).
  void followTimecode(double seconds);
  json::Value layerState(const std::string& layerId);  // the transport's: { clipId, pendingClipId, position, ... } or null
  void resync(double now);
  // Keeps the beat clock in phase with a session of four beats (Ableton Link).
  void syncBeat(double beat, double now);
  // A layer's clip runs at another clock's rate (a CDJ); nothing: its own again.
  void setExternalRate(const std::string& layerId, std::optional<double> rate) { bind(); transport_.setExternalRate(layerId, rate); }
  double beat() { bind(); return transport_.beat(); }
  void stopLayer(const std::string& layerId);
  // The clip a layer plays now ("" if none) and the one queued.
  std::string activeClip(const std::string& layerId);
  // Where the clip is (0..1 of its media), or nothing while it is not playing.
  std::optional<double> clipPosition(const std::string& layerId, const std::string& clipId);
  void seek(const std::string& layerId, double position);
  // Jumps to a cue point (0-5), or sets one at the playhead.
  void cue(const std::string& layerId, int index);
  void setCue(const std::string& layerId, const std::string& clipId, int index);
  // layer.<key> = value (opacity, blend, bypass, solo, name).
  void setLayerValue(const std::string& layerId, const std::string& key, const json::Value& value);
  void setPaused(bool paused);
  // clip.<key> (name, ...) of a clip in the selected deck.
  void setClipValue(const std::string& layerId, const std::string& clipId, const std::string& key, const json::Value& value);
  const json::Value* clip(const std::string& layerId, const std::string& clipId) const { return clipId.empty() ? nullptr : resolve(clipPath(layerId, clipId)); }

  // Decks: (id, name) in order; selecting one is a patch.
  std::vector<std::pair<std::string, std::string>> decks() const;
  void selectDeck(const std::string& deckId);
  // Structural edits through the composition port (engine/src/logic/composition.cpp).
  // They send the whole project; an empty string means done, else the error.
  QString addDeck();
  QString removeDeck(const std::string& deckId);
  QString renameDeck(const std::string& deckId, const QString& name);
  QString moveDeck(const std::string& deckId, int index);
  // Every playing clip backwards, forwards or at random ("backward", "forward",
  // "random"; "pause" pauses launched clips). pin: clips started later too; the
  // pinned one again lets go.
  QString setDirection(const std::string& mode, bool pin);
  // Cut or copied clips, pasted around a slot. Cut clips that play go on.
  bool copyClips(bool cut);
  QString pasteClips(const std::string& layerId, int column);
  bool canPaste() const { return clipboard_.isArray() && !clipboard_.asArray().empty(); }
  void removeClips();  // the selected ones
  QString insertColumn(int index);
  QString removeColumn(int index);
  QString clearLayerClips(const std::string& layerId);
  // Puts a clip of the selected deck into another slot (what was there swaps
  // places with it), or a copy of it.
  QString moveClip(const std::string& clipId, const std::string& layerId, int column, bool copy);
  QString addLayer(int index);  // index in project.layers (0 = bottom)
  QString removeLayer(const std::string& layerId);
  QString moveLayer(const std::string& layerId, int index);
  QString duplicateLayer(const std::string& layerId);
  int layerIndex(const std::string& layerId) const;  // in project.layers, -1 if absent

  // Layer groups (composition port). groupOf: the layer's group id or "".
  std::string groupOf(const std::string& layerId) const;
  const json::Value* group(const std::string& groupId) const { return groupId.empty() ? nullptr : resolve("groups/" + groupId); }
  QString createGroup(const std::string& layerId);
  QString joinGroup(const std::string& layerId, const std::string& groupId);
  QString leaveGroup(const std::string& layerId) { return joinGroup(layerId, std::string()); }
  QString ungroup(const std::string& groupId);
  void setGroupValue(const std::string& groupId, const std::string& key, const json::Value& value);

  // Clip slots of the selected deck, as patches (layers/<id>/clips/<deck>/<column>).
  // A generator clip of catalog source `sourceId`; replaces what was there.
  std::string placeSource(const std::string& layerId, int column, const std::string& sourceId, QString* error);
  void removeClip(const std::string& layerId, int column);
  // An effect clip: what is on it works on every layer below.
  std::string placeEffectClip(const std::string& layerId, int column, QString* error);
  // A sound file that plays with the clip and gives it its length; empty: none.
  void pairAudio(const std::string& clipPath, const std::string& file, double duration);
  // A picture that masks an owner; empty: none.
  void setMask(const std::string& owner, const std::string& file);
  // A media clip (kind "image" or "video") for the file at `path`.
  // What media.prepare found out about a file just placed: its length and size.
  void setMediaInfo(const std::string& clipId, const json::Value& info);
  std::string placeMedia(const std::string& layerId, int column, const std::string& kind, const std::string& path, const std::string& name, QString* error, double sequenceFps = 0);
  // The first empty slot of a layer in the selected deck, or -1.
  int firstEmptySlot(const std::string& layerId) const;
  // Puts other files into media clips (clip id -> path), in every deck.
  int relink(const std::map<std::string, std::string>& paths);
  // Every image and video clip in the project (all decks): { id, kind, path, name }.
  std::vector<json::Value> mediaClips() const;

  // The value at a patch path (object keys; array elements by id or index), or null.
  const json::Value* resolve(const std::string& path) const;
  // Paths of effect owners: a layer, or a clip of the selected deck.
  static std::string layerPath(const std::string& layerId) { return "layers/" + layerId; }
  std::string clipPath(const std::string& layerId, const std::string& clipId) const;
  // The selected clip of the selected layer ("" if none), set by the clip bank.
  std::string selectedClipId;
  // With Shift: the clips from there to here in the layer; edits go to all.
  std::vector<std::string> selectedClips;
  bool isSelected(const std::string& clipId) const;
  void selectRange(const std::string& layerId, int from, int to);

  // The patch path of `rest` under an owner; the composition is "".
  static std::string under(const std::string& owner, const std::string& rest) { return owner.empty() ? rest : owner + "/" + rest; }
  // The object at an owner path, the project itself for "".
  const json::Value* ownerValue(const std::string& owner) const;
  // Sets owner.<key> (volume, pan, ...), as a patch.
  void setOwnerValue(const std::string& owner, const std::string& key, const json::Value& value);
  // The same for a property of the parameter tables: dashboard dials on it
  // follow, and the clip bank redraws when a clip changed.
  void setOwnerProperty(const std::string& owner, const std::string& scope, const std::string& key, const json::Value& value);
  // params.<key> of a generator clip.
  void setSourceParam(const std::string& clipPath, const std::string& key, const json::Value& value);
  // A dashboard dial (0-7): which parameter it turns ("" for none), and turning it (0..1).
  void assignDial(const std::string& owner, const std::string& scope, int index, const std::string& key);
  void turnDial(const std::string& owner, const std::string& scope, int index, double value);
  QString setPersistent(const std::string& clipId, bool on);
  void setCompositionSize(int width, int height);
  // An owner's effect stack (owner: layerPath, clipPath, "groups/<id>" or ""
  // for the composition), as patches: <owner>/effects/..., or with `audio`
  // <owner>/audioEffects/....
  const json::Value* effect(const std::string& owner, const std::string& effectId, bool audio = false) const;
  // Adds an effect of catalog type `type` with its default parameters at the
  // end of the stack; returns its id, or "" (with `error`) if it cannot.
  std::string addEffect(const std::string& owner, const std::string& type, QString* error, bool audio = false);
  void removeEffect(const std::string& owner, const std::string& effectId, bool audio = false);
  void moveEffect(const std::string& owner, const std::string& effectId, int index, bool audio = false);
  // effect.<key> (enabled, opacity, blend) and effect.params.<key>.
  void setEffectValue(const std::string& owner, const std::string& effectId, const std::string& key, const json::Value& value, bool audio = false);
  void setEffectParam(const std::string& owner, const std::string& effectId, const std::string& key, const json::Value& value, bool audio = false);

  // Parameter animation (owner: a patch path as for effects, "" for the
  // composition). setAnimation with null removes it. The animated values go
  // to the engine as transport.frame params every frame; the stored value stays.
  const json::Value* animation(const std::string& owner, const std::string& key) const;
  // restart: from the start of the animation, else from where it is.
  void setAnimation(const std::string& owner, const std::string& key, const json::Value& animation, bool restart = true);
  // Where the animation is (0..1 over its cycle) and, for Audio Analysis, the
  // level it follows, as of the last transportFrame.
  double animationPosition(const std::string& owner, const std::string& key) const;
  double animationLevel(const std::string& owner, const std::string& key) const;
  // The bands of an FFT source ("composition", "layer", ...) as `owner` hears it, or null.
  const std::vector<double>* spectrumFor(const std::string& owner, const std::string& source) const;
  // The params of the last transportFrame: { <patch path>: value }.
  const json::Value& animatedParams() const { return params_; }
  // Audio Analysis: the spectra this frame's animations read, and the
  // (source, id) pairs the last frame asked for (spectrum.subscribe).
  void setSpectra(logic::Spectra spectra) { spectra_ = std::move(spectra); }
  const std::vector<std::pair<std::string, std::string>>& spectrumRequests() const { return spectrumRequests_; }

  // project.shortcuts, replaced as a whole (a patch).
  void setShortcuts(const json::Array& shortcuts);
  // A key through logic::ShortcutEngine: parameter writes become patches;
  // the actions to run are returned. handled: a shortcut used the key.
  std::vector<logic::ShortcutAction> handleKey(const QString& code, bool shift, bool ctrl, bool alt, bool down, bool repeat, bool* handled);
  // OSC and DMX shortcuts, the same way.
  std::vector<logic::ShortcutAction> handleOsc(const std::string& address, const json::Value& args, bool* handled);
  std::vector<logic::ShortcutAction> handleDmx(int universe, const std::vector<std::uint8_t>& data);
  // MIDI shortcuts; handled when a learned shortcut matched.
  std::vector<logic::ShortcutAction> handleMidi(const std::vector<std::uint8_t>& data, const std::string& device, bool* handled = nullptr);
  // MIDI feedback messages for values that changed since last sent.
  std::vector<logic::ShortcutEngine::Feedback> midiFeedback(const std::function<bool(const std::string&)>& actionState = {});
  // Values of OSC shortcuts that changed: { address, args }.
  std::vector<json::Value> oscFeedback(const std::function<bool(const std::string&)>& actionState = {}) { return shortcuts_.oscFeedback(project_, selection(), actionState); }
  void forgetOsc() { shortcuts_.forgetOsc(); }
  // A composition value (bpm from MIDI clock, ...), sent as a patch.
  void setCompositionValue(const std::string& key, const json::Value& value);
  // The Resolume OSC address tree (logic::applyOSC, the port of reference/controls.js):
  // changes the project and plays, stops and seeks through the transport.
  // Returns whether the address was handled; selectLayer/selectClip ids for the window.
  bool applyOscControl(const json::Value& message, double now, std::string* selectLayer, std::string* selectClip);

  // The edits since the last call, as project.patch operations.
  std::vector<json::Value> takeOps();

  // The transport.frame body for `now` (seconds).
  json::Value transportFrame(double now);

  QString selectedLayerId;

 signals:
  void structureChanged();  // a new project: rebuild views
  void projectChanged();    // a new project: send project.load
  void edited();            // values changed: operations wait in takeOps()
  void playbackChanged();   // something started or stopped
  void deckChanged();       // another deck is shown
  void slotsChanged();      // a clip slot changed
  void historyChanged();
  void dirtyChanged(bool dirty);

 private:
  void bind();
  std::string snapshot() const;
  void step(std::vector<std::string>& from, std::vector<std::string>& to);
  void startHistory();
  void touched();
  std::vector<std::string> undo_, redo_;
  std::string lastHistory_;
  QTimer historyTimer_;
  bool dirty_ = false, stepping_ = false;
  void queueWrites(const logic::ShortcutOutcome& outcome);
  logic::ShortcutSelection selection() const { return {selectedLayerId.toStdString(), selectedClipId, groupOf(selectedLayerId.toStdString())}; }
  json::Array* effectsOf(const std::string& owner, bool audio = false);
  json::Value* resolveMutable(const std::string& path);
  json::Array* slotsOf(const std::string& layerId);
  bool editable(const std::string& layerId, int column, QString* error) const;
  json::Value clipboard_;  // [{ layer, column, data }]: offsets from the lowest, leftmost clip
  void setSlot(const std::string& layerId, int column, const json::Value& clip);
  template <typename Edit> QString structural(Edit edit);
  json::Value project_;
  std::vector<json::Value> ops_;
  logic::ShortcutEngine shortcuts_;
  std::uint64_t keyCount_ = 0;
  logic::Animator animator_;
  logic::Spectra spectra_;
  std::vector<std::pair<std::string, std::string>> spectrumRequests_;
  std::map<std::string, int> animationIds_;  // "<owner>|<key>" -> animator state
  double lastFrame_ = -1;
  json::Value params_ = json::Object{};
  json::Value animatedParams(const json::Value& frames, double dt, double beat);
  logic::Transport transport_;
  bool replaced_ = true;
};

}  // namespace prism::ui
