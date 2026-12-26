#include "project_state.h"

#include "logic/composition.h"
#include "logic/controls.h"
#include "logic/model.h"
#include "logic/registry.h"
#include "logic/smpte.h"
#include "logic/track_triggers.h"
#include "output/dmx.h"
#include "output/output_model.h"

#include <algorithm>

namespace prism::ui {

namespace {
std::string text(const json::Value* v) { return v && v->isString() ? v->asString() : std::string(); }
}  // namespace

ProjectState::ProjectState(QObject* parent) : QObject(parent) {
  // The sections the Electron app's app.js registers: without them a project loses its outputs,
  // fixtures and track triggers when it is opened, saved, undone or rebuilt.
  static const bool registered = [] {
    logic::registerProjectExtension("advancedOutput", [](const json::Value& value, const json::Value& project) {
      return output::normalizeOutputConfig(value, json::Object{{"compositionWidth", *project.find("width")}, {"compositionHeight", *project.find("height")}});
    });
    logic::registerProjectExtension("dmx", [](const json::Value& value, const json::Value&) { return output::normalizeDmxConfig(value); });
    logic::registerProjectExtension("trackTriggers", [](const json::Value& value, const json::Value&) { return logic::normalizeTrackTriggers(value); });
    return true;
  }();
  (void)registered;
  historyTimer_.setSingleShot(true);
  historyTimer_.setInterval(250);
  connect(&historyTimer_, &QTimer::timeout, this, &ProjectState::commitHistory);
  connect(this, &ProjectState::edited, this, &ProjectState::touched);
  connect(this, &ProjectState::slotsChanged, this, &ProjectState::touched);
}

std::string ProjectState::snapshot() const {
  json::Value copy = json::parse(json::serialize(project_));
  json::Object* project = json::mutableObject(copy);
  if (!project) return {};
  (*project)["selectedDeckId"] = json::Value();
  if (json::Array* layers = project->count("layers") ? json::mutableArray((*project)["layers"]) : nullptr)
    for (json::Value& layer : *layers) if (json::Object* object = json::mutableObject(layer)) (*object)["activeClipId"] = json::Value();
  return json::serialize(copy);
}

void ProjectState::touched() {
  if (stepping_) return;
  setDirty(true);
  const bool could = canUndo();
  historyTimer_.start();
  if (!could) emit historyChanged();
}

void ProjectState::setDirty(bool dirty) {
  if (dirty == dirty_) return;
  dirty_ = dirty;
  emit dirtyChanged(dirty);
}

void ProjectState::startHistory() {
  historyTimer_.stop();
  undo_.clear();
  redo_.clear();
  lastHistory_ = snapshot();
  setDirty(false);
  emit historyChanged();
}

void ProjectState::commitHistory() {
  historyTimer_.stop();
  std::string now = snapshot();
  if (now != lastHistory_) {
    undo_.push_back(std::move(lastHistory_));
    if (undo_.size() > 60) undo_.erase(undo_.begin());
    redo_.clear();
    lastHistory_ = std::move(now);
  }
  emit historyChanged();
}

void ProjectState::amendHistory() {
  historyTimer_.stop();
  lastHistory_ = snapshot();
  emit historyChanged();
}

void ProjectState::step(std::vector<std::string>& from, std::vector<std::string>& to) {
  if (historyTimer_.isActive()) commitHistory();
  if (from.empty()) return;
  to.push_back(lastHistory_);
  lastHistory_ = std::move(from.back());
  from.pop_back();
  // The deck shown and what plays stay, where they still exist.
  const std::string deck = selectedDeckId();
  std::map<std::string, json::Value> active;
  for (const json::Value* layer : layersTopDown()) if (const json::Value* clip = layer->find("activeClipId")) active[text(layer->find("id"))] = *clip;
  json::Value next = json::parse(lastHistory_);
  json::Object& project = *json::mutableObject(next);
  if (json::Array* layers = json::mutableArray(project["layers"]))
    for (json::Value& layer : *layers) if (const auto found = active.find(text(layer.find("id"))); found != active.end()) (*json::mutableObject(layer))["activeClipId"] = found->second;
  std::string shown;
  if (const json::Value* decks = next.find("decks"); decks && decks->isArray())
    for (const json::Value& item : decks->asArray()) if (shown.empty() || text(item.find("id")) == deck) shown = text(item.find("id"));
  project["selectedDeckId"] = shown;
  project_ = logic::validateProject(next);
  ops_.clear();
  if (layer(selectedLayerId.toStdString()) == nullptr) {
    const auto layers = layersTopDown();
    selectedLayerId = layers.empty() ? QString() : QString::fromStdString(text(layers.front()->find("id")));
  }
  stepping_ = true;
  emit structureChanged();
  emit projectChanged();
  stepping_ = false;
  setDirty(true);
  emit historyChanged();
}

int ProjectState::relink(const std::map<std::string, std::string>& paths) {
  int changed = 0;
  json::Value* layers = const_cast<json::Value*>(project_.find("layers"));
  if (!layers || !layers->isArray()) return 0;
  for (json::Value& layer : *json::mutableArray(*layers)) {
    json::Value* decks = const_cast<json::Value*>(layer.find("clips"));
    if (!decks || !decks->isObject()) continue;
    for (auto& [deck, row] : *json::mutableObject(*decks)) {
      if (!row.isArray()) continue;
      for (json::Value& clip : *json::mutableArray(row)) {
        const auto found = clip.isObject() ? paths.find(text(clip.find("id"))) : paths.end();
        if (found == paths.end() || text(clip.find("path")) == found->second) continue;
        (*json::mutableObject(clip))["path"] = found->second;
        (*json::mutableObject(clip))["url"] = "";
        ops_.push_back(json::Object{{"op", "set"}, {"path", "layers/" + text(layer.find("id")) + "/clips/" + deck + "/" + found->first + "/path"}, {"value", found->second}});
        ++changed;
      }
    }
  }
  if (changed) { emit slotsChanged(); emit edited(); }
  return changed;
}

bool ProjectState::loadCatalog(const QString& path, QString* error) {
  try {
    logic::Registry::instance().load(path.toStdString());
    return true;
  } catch (const std::exception& problem) {
    if (error) *error = QString::fromUtf8(problem.what());
    return false;
  }
}

void ProjectState::reset() {
  project_ = logic::validateProject(logic::createProject());
  replaced_ = true;
  ops_.clear();
  const auto layers = layersTopDown();
  selectedLayerId = layers.empty() ? QString() : QString::fromStdString(text(layers.front()->find("id")));
  startHistory();
  emit structureChanged();
  emit projectChanged();
}

void ProjectState::load(const json::Value& input) {
  json::Value validated = logic::validateProject(input);
  project_ = std::move(validated);
  replaced_ = true;
  ops_.clear();
  const auto layers = layersTopDown();
  selectedLayerId = layers.empty() ? QString() : QString::fromStdString(text(layers.front()->find("id")));
  startHistory();
  emit structureChanged();
  emit projectChanged();
}

json::Value ProjectState::serialized() const { return logic::serializeProject(project_); }

std::string ProjectState::selectedDeckId() const { return text(project_.find("selectedDeckId")); }

int ProjectState::columns() const {
  const json::Value* columns = project_.find("columns");
  return columns && columns->isNumber() ? static_cast<int>(columns->asNumber()) : 8;
}

std::vector<const json::Value*> ProjectState::layersTopDown() const {
  std::vector<const json::Value*> out;
  if (const json::Value* layers = project_.find("layers"); layers && layers->isArray())
    for (auto it = layers->asArray().rbegin(); it != layers->asArray().rend(); ++it) out.push_back(&*it);
  return out;
}

const json::Value* ProjectState::layer(const std::string& id) const {
  if (const json::Value* layers = project_.find("layers"); layers && layers->isArray())
    for (const json::Value& layer : layers->asArray()) if (text(layer.find("id")) == id) return &layer;
  return nullptr;
}

namespace {
const json::Value* slotOf(const json::Value& layer, const std::string& deck, int column) {
  const json::Value* clips = layer.find("clips");
  const json::Value* row = clips && clips->isObject() ? clips->find(deck) : nullptr;
  if (!row || !row->isArray() || column < 0 || column >= static_cast<int>(row->asArray().size())) return nullptr;
  const json::Value& clip = row->asArray()[static_cast<std::size_t>(column)];
  return clip.isObject() ? &clip : nullptr;
}
bool isPersistent(const json::Value* clip) {
  const json::Value* on = clip ? clip->find("persistent") : nullptr;
  return on && on->isBool() && on->asBool();
}
}  // namespace

// As visibleSlot() (logic/composition.cpp), without building values: the grid asks for every slot it paints.
const json::Value* ProjectState::clipAt(const json::Value& layer, int column) const {
  const json::Value* decks = project_.find("decks");
  if (decks && decks->isArray())
    for (const json::Value& deck : decks->asArray())
      if (const json::Value* clip = slotOf(layer, text(deck.find("id")), column); isPersistent(clip)) return clip;
  return slotOf(layer, selectedDeckId(), column);
}

const json::Value* ProjectState::coveredAt(const json::Value& layer, int column) const {
  const json::Value *own = slotOf(layer, selectedDeckId(), column), *shown = clipAt(layer, column);
  return own && own != shown ? own : nullptr;
}

std::string ProjectState::deckOf(const std::string& layerId, const std::string& clipId) const {
  const json::Value* owner = layer(layerId);
  const json::Value* clips = owner ? owner->find("clips") : nullptr;
  if (!clips || !clips->isObject() || clipId.empty()) return {};
  const auto has = [&](const std::string& deck) {
    const json::Value* row = clips->find(deck);
    if (row && row->isArray()) for (const json::Value& clip : row->asArray()) if (clip.isObject() && text(clip.find("id")) == clipId) return true;
    return false;
  };
  if (has(selectedDeckId())) return selectedDeckId();
  for (const auto& [deck, row] : clips->asObject()) { (void)row; if (has(deck)) return deck; }
  return {};
}

std::string ProjectState::clipPath(const std::string& layerId, const std::string& clipId) const {
  const std::string deck = deckOf(layerId, clipId);
  return layerPath(layerId) + "/clips/" + (deck.empty() ? selectedDeckId() : deck) + "/" + clipId;
}

bool ProjectState::isSelected(const std::string& clipId) const {
  return !clipId.empty() && (clipId == selectedClipId || std::find(selectedClips.begin(), selectedClips.end(), clipId) != selectedClips.end());
}

void ProjectState::selectRange(const std::string& layerId, int from, int to) {
  selectedClips.clear();
  const json::Value* owner = layer(layerId);
  for (int column = std::min(from, to); owner && column <= std::max(from, to); ++column)
    if (const json::Value* clip = clipAt(*owner, column)) selectedClips.push_back(text(clip->find("id")));
}

void ProjectState::bind() {
  transport_.bind(project_, replaced_);
  replaced_ = false;
}

void ProjectState::trigger(const std::string& layerId, const std::string& clipId, double now, const std::string& inputId, const std::string& destination) {
  bind();
  json::Object options{{"selectedLayerId", destination.empty() ? selectedLayerId.toStdString() : destination}};
  if (!inputId.empty()) options["inputId"] = inputId;
  transport_.triggerRouted(layerId, clipId, now, options);
  emit playbackChanged();
}

void ProjectState::release(const std::string& layerId, const std::string& clipId, const std::string& inputId) {
  bind();
  const json::Value input(inputId);
  if (transport_.release(layerId, clipId, inputId.empty() ? nullptr : &input)) emit playbackChanged();
}

void ProjectState::triggerColumn(int column, double now, const std::string& inputId) {
  const auto ignores = [](const json::Value* value) { const json::Value* v = value ? value->find("ignoreColumn") : nullptr; return v && v->isBool() && v->asBool(); };
  for (const json::Value* layer : layersTopDown()) {
    const std::string layerId = text(layer->find("id"));
    const json::Value* clip = clipAt(*layer, column);
    if (!clip || ignores(layer) || ignores(clip) || ignores(group(groupOf(layerId)))) continue;
    // A clip that ignores columns also keeps playing through them.
    const std::string active = activeClip(layerId);
    if (ignores(active.empty() ? nullptr : this->clip(layerId, active))) continue;
    // A column plays each clip on its own layer, whatever the clip's target is.
    bind();
    json::Object options{{"target", "own"}};
    if (!inputId.empty()) options["inputId"] = inputId;
    transport_.triggerRouted(layerId, text(clip->find("id")), now, options);
    emit playbackChanged();
  }
}

void ProjectState::releaseColumn(int column, const std::string& inputId) {
  for (const json::Value* layer : layersTopDown())
    if (const json::Value* clip = clipAt(*layer, column)) release(text(layer->find("id")), text(clip->find("id")), inputId);
}

void ProjectState::followTimecode(double seconds) {
  for (const json::Value* layer : layersTopDown()) {
    const std::string layerId = text(layer->find("id")), clipId = activeClip(layerId);
    const json::Value* clip = clipId.empty() ? nullptr : this->clip(layerId, clipId);
    const json::Value* smpte = clip ? clip->find("smpte") : nullptr;
    if (!smpte || !smpte->isBool() || !smpte->asBool()) continue;
    const auto number = [&](const char* key, double fallback) { const json::Value* v = clip->find(key); return v && v->isNumber() ? v->asNumber() : fallback; };
    const double duration = number("duration", 1);
    const auto position = logic::clipTimeFromTimecode(seconds, number("smpteOffset", 0), duration, number("inPoint", 0), number("outPoint", 1), text(clip->find("smpteEnd")).empty() ? "hold" : text(clip->find("smpteEnd")));
    if (const auto now = clipPosition(layerId, clipId); position && now && std::abs(*position - *now) * duration > 0.04) seek(layerId, *position);
  }
}

json::Value ProjectState::layerState(const std::string& layerId) {
  bind();
  return transport_.getState(layerId);
}

void ProjectState::resync(double now) {
  bind();
  transport_.resync(now);
}

void ProjectState::syncBeat(double beat, double now) {
  bind();
  const json::Value bar(4);
  transport_.syncBeat(beat, &bar, now);
}

void ProjectState::stopLayer(const std::string& layerId) {
  bind();
  transport_.stop(layerId);
  emit playbackChanged();
}

std::string ProjectState::activeClip(const std::string& layerId) {
  bind();
  const json::Value state = transport_.getState(layerId);
  return text(state.find("clipId"));
}

void ProjectState::setLayerValue(const std::string& layerId, const std::string& key, const json::Value& value) {
  json::Value* layers = const_cast<json::Value*>(project_.find("layers"));
  if (!layers) return;
  for (json::Value& layer : *json::mutableArray(*layers)) {
    if (text(layer.find("id")) != layerId) continue;
    (*json::mutableObject(layer))[key] = value;
    ops_.push_back(json::Object{{"op", "set"}, {"path", "layers/" + layerId + "/" + key}, {"value", value}});
    emit edited();
    return;
  }
}

void ProjectState::setClipValue(const std::string& layerId, const std::string& clipId, const std::string& key, const json::Value& value) {
  const std::string path = clipPath(layerId, clipId);
  json::Value* found = clipId.empty() ? nullptr : resolveMutable(path);
  if (!found || !found->isObject()) return;
  (*json::mutableObject(*found))[key] = value;
  ops_.push_back(json::Object{{"op", "set"}, {"path", path + "/" + key}, {"value", value}});
  emit slotsChanged();
  emit edited();
}

void ProjectState::setPaused(bool paused) {
  (*json::mutableObject(project_))["paused"] = paused;
  ops_.push_back(json::Object{{"op", "set"}, {"path", "paused"}, {"value", paused}});
  emit edited();
}

std::vector<std::pair<std::string, std::string>> ProjectState::decks() const {
  std::vector<std::pair<std::string, std::string>> out;
  if (const json::Value* decks = project_.find("decks"); decks && decks->isArray())
    for (const json::Value& deck : decks->asArray()) out.push_back({text(deck.find("id")), text(deck.find("name"))});
  return out;
}

void ProjectState::selectDeck(const std::string& deckId) {
  if (deckId == selectedDeckId()) return;
  bool known = false;
  for (const auto& [id, name] : decks()) known = known || id == deckId;
  if (!known) return;
  (*json::mutableObject(project_))["selectedDeckId"] = deckId;
  ops_.push_back(json::Object{{"op", "set"}, {"path", "selectedDeckId"}, {"value", deckId}});
  selectedClipId.clear();
  emit deckChanged();
  emit edited();
}

int ProjectState::layerIndex(const std::string& layerId) const {
  if (const json::Value* layers = project_.find("layers"); layers && layers->isArray())
    for (std::size_t i = 0; i < layers->asArray().size(); ++i)
      if (text(layers->asArray()[i].find("id")) == layerId) return static_cast<int>(i);
  return -1;
}

template <typename Edit>
QString ProjectState::structural(Edit edit) {
  if (historyTimer_.isActive()) commitHistory();
  try {
    const std::string error = edit();
    if (!error.empty()) return QString::fromStdString(error);
  } catch (const std::exception& problem) {
    return QString::fromUtf8(problem.what());
  }
  ops_.clear();
  if (layer(selectedLayerId.toStdString()) == nullptr) {
    const auto layers = layersTopDown();
    selectedLayerId = layers.empty() ? QString() : QString::fromStdString(text(layers.front()->find("id")));
  }
  setDirty(true);
  commitHistory();
  emit structureChanged();
  emit projectChanged();
  return {};
}

std::string ProjectState::groupOf(const std::string& layerId) const {
  const json::Value* found = layer(layerId);
  return found ? text(found->find("groupId")) : std::string();
}

QString ProjectState::createGroup(const std::string& layerId) {
  return structural([&] { logic::createGroupForLayer(project_, json::Value(layerId), nullptr); return std::string(); });
}

QString ProjectState::joinGroup(const std::string& layerId, const std::string& groupId) {
  return structural([&] {
    logic::setLayerGroup(project_, json::Value(layerId), groupId.empty() ? json::Value() : json::Value(groupId));
    logic::pruneGroups(project_);
    return std::string();
  });
}

QString ProjectState::ungroup(const std::string& groupId) {
  return structural([&] { logic::ungroup(project_, json::Value(groupId)); return std::string(); });
}

void ProjectState::setGroupValue(const std::string& groupId, const std::string& key, const json::Value& value) {
  json::Value* found = groupId.empty() ? nullptr : resolveMutable("groups/" + groupId);
  if (!found || !found->isObject()) return;
  (*json::mutableObject(*found))[key] = value;
  ops_.push_back(json::Object{{"op", "set"}, {"path", "groups/" + groupId + "/" + key}, {"value", value}});
  emit edited();
}

// The composition port returns "" or an error code; a returned id is a success.
QString ProjectState::addDeck() {
  return structural([&] { logic::addDeck(project_, nullptr, nullptr); return std::string(); });
}
QString ProjectState::removeDeck(const std::string& deckId) {
  return structural([&] { logic::removeDeck(project_, json::Value(deckId)); return std::string(); });
}

QString ProjectState::renameDeck(const std::string& deckId, const QString& name) {
  return structural([&] { const json::Value value(name.toStdString()); logic::renameDeck(project_, json::Value(deckId), &value); return std::string(); });
}

QString ProjectState::moveDeck(const std::string& deckId, int index) {
  return structural([&] { logic::moveDeck(project_, json::Value(deckId), json::Value(index)); return std::string(); });
}

QString ProjectState::setDirection(const std::string& mode, bool pin) {
  return structural([&] {
    bind();
    const json::Value* pinned = project_.find("directionPin");
    if (pin && pinned && pinned->isString() && pinned->asString() == mode) (*json::mutableObject(project_))["directionPin"] = json::Value();
    else transport_.setGlobalDirection(mode, pin);
    return std::string();
  });
}

bool ProjectState::copyClips(bool cut) {
  std::vector<std::string> ids = selectedClips;
  if (ids.empty() && !selectedClipId.empty()) ids.push_back(selectedClipId);
  struct Found { json::Value slot; int layer, column; };
  std::vector<Found> found;
  for (const std::string& id : ids) {
    const json::Value slot = logic::findClipSlot(project_, json::Value(id));
    if (slot.isObject()) found.push_back({slot, layerIndex(text(slot.find("layerId"))), static_cast<int>(slot.find("column")->asNumber())});
  }
  if (found.empty()) return false;
  int bottom = found.front().layer, left = found.front().column;
  for (const Found& item : found) { bottom = std::min(bottom, item.layer); left = std::min(left, item.column); }
  json::Array items;
  for (const Found& item : found) items.push_back(json::Object{{"layer", item.layer - bottom}, {"column", item.column - left}, {"data", logic::copyClip(project_, item.slot, cut ? "cut" : "copy")}});
  clipboard_ = items;
  return true;
}

QString ProjectState::pasteClips(const std::string& layerId, int column) {
  if (!canPaste()) return tr("Copy or cut a clip first.");
  const int base = layerIndex(layerId);
  const json::Value* layers = project_.find("layers");
  std::vector<json::Value> targets;
  for (const json::Value& item : clipboard_.asArray()) {
    const auto at = static_cast<std::size_t>(base + static_cast<int>(item.find("layer")->asNumber()));
    if (base < 0 || !layers || at >= layers->asArray().size()) return tr("There is no layer for every clip above this one.");
    targets.push_back(json::Object{{"layerId", *layers->asArray()[at].find("id")}, {"deckId", selectedDeckId()}, {"column", column + item.find("column")->asNumber()}});
  }
  const auto paste = [&](json::Value& project, json::Value& clipboard) {
    std::vector<std::string> ids;
    for (std::size_t i = 0; i < targets.size(); ++i) ids.push_back(logic::pasteClip(project, targets[i], *const_cast<json::Value*>((*json::mutableArray(clipboard))[i].find("data"))));
    return ids;
  };
  // All of them or none: tried on a copy first.
  try {
    json::Value trial = json::parse(json::serialize(project_)), items = json::parse(json::serialize(clipboard_));
    paste(trial, items);
  } catch (const std::exception& problem) {
    return QString::fromUtf8(problem.what());
  }
  std::vector<std::string> playing, pasted;
  for (const json::Value* layer : layersTopDown()) if (const std::string id = activeClip(text(layer->find("id"))); !id.empty()) playing.push_back(id);
  const QString error = structural([&] {
    pasted = paste(project_, clipboard_);
    // A clip that was playing goes on where it is now.
    for (const std::string& id : playing) {
      const json::Value slot = logic::findClipSlot(project_, json::Value(id));
      json::Value* owner = slot.isObject() ? resolveMutable("layers/" + text(slot.find("layerId"))) : nullptr;
      const json::Value* active = owner ? owner->find("activeClipId") : nullptr;
      if (owner && (!active || !active->isString())) (*json::mutableObject(*owner))["activeClipId"] = id;
    }
    return std::string();
  });
  if (error.isEmpty()) { selectedLayerId = QString::fromStdString(layerId); selectedClipId = pasted.empty() ? std::string() : pasted.front(); selectedClips = pasted; emit slotsChanged(); }
  return error;
}

void ProjectState::removeClips() {
  std::vector<std::string> ids = selectedClips;
  if (ids.empty() && !selectedClipId.empty()) ids.push_back(selectedClipId);
  const std::string layerId = selectedLayerId.toStdString();
  for (const std::string& id : ids)
    if (const json::Value* owner = layer(layerId))
      for (int column = 0; column < columns(); ++column)
        if (const json::Value* clip = clipAt(*owner, column); clip && text(clip->find("id")) == id) { removeClip(layerId, column); break; }
  selectedClips.clear();
  selectedClipId.clear();
  emit slotsChanged();
}

QString ProjectState::insertColumn(int index) {
  return structural([&] { const json::Value at(index); logic::insertColumn(project_, &at); return std::string(); });
}

QString ProjectState::removeColumn(int index) {
  return structural([&] { logic::removeColumn(project_, json::Value(index)); return std::string(); });
}

QString ProjectState::clearLayerClips(const std::string& layerId) {
  return structural([&] { logic::clearLayerClips(project_, json::Value(layerId)); return std::string(); });
}

QString ProjectState::moveClip(const std::string& clipId, const std::string& layerId, int column, bool copy) {
  const json::Value from = logic::findClipSlot(project_, json::Value(clipId));
  if (!from.isObject()) return tr("That clip is gone.");
  const json::Value to = json::Object{{"layerId", layerId}, {"deckId", selectedDeckId()}, {"column", column}};
  return structural([&] {
    if (copy) {
      json::Value clipboard = logic::copyClip(project_, from);
      logic::pasteClip(project_, to, clipboard);
    } else logic::moveClip(project_, from, to, true);
    return std::string();
  });
}

QString ProjectState::addLayer(int index) {
  return structural([&] {
    const json::Value at(index);
    const std::string id = logic::addLayer(project_, nullptr, &at);
    selectedLayerId = QString::fromStdString(id);
    return std::string();
  });
}
QString ProjectState::removeLayer(const std::string& layerId) {
  return structural([&] { logic::removeLayer(project_, json::Value(layerId)); return std::string(); });
}
QString ProjectState::moveLayer(const std::string& layerId, int index) {
  return structural([&] { logic::moveLayer(project_, json::Value(layerId), json::Value(index)); return std::string(); });
}
QString ProjectState::duplicateLayer(const std::string& layerId) {
  return structural([&] {
    selectedLayerId = QString::fromStdString(logic::duplicateLayer(project_, json::Value(layerId)));
    return std::string();
  });
}

json::Array* ProjectState::slotsOf(const std::string& layerId) {
  json::Value* layers = const_cast<json::Value*>(project_.find("layers"));
  if (!layers) return nullptr;
  for (json::Value& layer : *json::mutableArray(*layers)) {
    if (text(layer.find("id")) != layerId) continue;
    json::Value* clips = const_cast<json::Value*>(layer.find("clips"));
    json::Value* row = clips && clips->isObject() ? const_cast<json::Value*>(clips->find(selectedDeckId())) : nullptr;
    return row ? json::mutableArray(*row) : nullptr;
  }
  return nullptr;
}

void ProjectState::setSlot(const std::string& layerId, int column, const json::Value& clip) {
  json::Array* row = slotsOf(layerId);
  if (!row || column < 0 || column >= columns()) return;
  if (static_cast<int>(row->size()) <= column) row->resize(static_cast<std::size_t>(column) + 1);
  const json::Value previous = (*row)[static_cast<std::size_t>(column)];
  // The playing clip goes away: stop the layer first.
  if (previous.isObject() && !activeClip(layerId).empty() && text(previous.find("id")) == activeClip(layerId)) stopLayer(layerId);
  (*row)[static_cast<std::size_t>(column)] = clip;
  ops_.push_back(json::Object{{"op", "set"}, {"path", "layers/" + layerId + "/clips/" + selectedDeckId() + "/" + std::to_string(column)},
                              {"value", clip.isNull() ? json::Value() : json::parse(json::serialize(clip))}});
  emit slotsChanged();
  emit edited();
}

bool ProjectState::editable(const std::string& layerId, int column, QString* error) const {
  const json::Value* owner = layer(layerId);
  const json::Value* locked = owner ? owner->find("locked") : nullptr;
  QString problem;
  if (locked && locked->isBool() && locked->asBool()) problem = tr("%1 is locked. Unlock it in the layer panel to change its content.").arg(QString::fromStdString(text(owner->find("name"))));
  else if (owner && clipAt(*owner, column) && isPersistent(clipAt(*owner, column)) && clipAt(*owner, column) != slotOf(*owner, selectedDeckId(), column))
    problem = tr("This slot is covered by a clip that is on every deck. Choose another slot.");
  if (problem.isEmpty()) return true;
  if (error) *error = problem;
  return false;
}

std::string ProjectState::placeEffectClip(const std::string& layerId, int column, QString* error) {
  if (!slotsOf(layerId) || column < 0 || column >= columns()) { if (error) *error = tr("Choose a clip slot first."); return {}; }
  if (!editable(layerId, column, error)) return {};
  const json::Value kind("effect");
  const json::Value options = json::Object{{"name", tr("Effect clip").toStdString()}};
  const json::Value clip = logic::createClip(&kind, &options);
  setSlot(layerId, column, clip);
  return text(clip.find("id"));
}

void ProjectState::pairAudio(const std::string& path, const std::string& file, double duration) {
  const json::Value* clip = resolve(path);
  if (!clip || !clip->isObject()) return;
  const auto number = [&](const char* key) { const json::Value* v = clip->find(key); return v && v->isNumber() ? v->asNumber() : 0.0; };
  const double own = number("videoDuration") > 0 ? number("videoDuration") : number("duration");
  const std::string kind = text(clip->find("kind")), id = text(clip->find("id"));
  if (file.empty()) {
    setOwnerValue(path, "audio", json::Value());
    setOwnerValue(path, "duration", own);
    setOwnerValue(path, "useAudio", kind == "video" || kind == "audio");
  } else {
    setOwnerValue(path, "videoDuration", own);
    setOwnerValue(path, "audio", json::Object{{"id", id + "-sound-" + std::to_string(std::hash<std::string>{}(file) % 1000000)}, {"path", file}, {"url", ""}, {"duration", duration}});
    setOwnerValue(path, "duration", duration);
    setOwnerValue(path, "useAudio", true);
  }
  emit slotsChanged();
}

void ProjectState::setMask(const std::string& owner, const std::string& file) {
  setOwnerValue(owner, "mask", file.empty() ? json::Value()
                                            : json::Value(json::Object{{"id", "mask-" + std::to_string(std::hash<std::string>{}(file + owner) % 100000000)}, {"path", file}, {"url", ""}, {"enabled", true}, {"invert", false}}));
}

std::string ProjectState::placeSource(const std::string& layerId, int column, const std::string& sourceId, QString* error) {
  const json::Value* definition = logic::Registry::instance().definition(logic::Registry::Kind::Source, sourceId);
  auto fail = [&](const QString& message) { if (error) *error = message; return std::string(); };
  if (!definition) return fail(tr("That source is not available."));
  if (!slotsOf(layerId) || column < 0 || column >= columns()) return fail(tr("Choose a clip slot first."));
  if (!editable(layerId, column, error)) return {};
  const json::Value kind("source");
  const json::Value options = json::Object{{"name", *definition->find("name")}, {"source", sourceId}};
  const json::Value clip = logic::createClip(&kind, &options);
  setSlot(layerId, column, clip);
  return text(clip.find("id"));
}

void ProjectState::setMediaInfo(const std::string& clipId, const json::Value& info) {
  json::Value* layers = const_cast<json::Value*>(project_.find("layers"));
  if (!layers || !layers->isArray()) return;
  for (json::Value& layer : *json::mutableArray(*layers)) {
    json::Value* decks = const_cast<json::Value*>(layer.find("clips"));
    if (!decks || !decks->isObject()) continue;
    for (auto& [deck, row] : *json::mutableObject(*decks)) {
      if (!row.isArray()) continue;
      for (json::Value& clip : *json::mutableArray(row)) {
        if (!clip.isObject() || text(clip.find("id")) != clipId) continue;
        bool any = false;
        for (const char* key : {"duration", "nativeWidth", "nativeHeight"}) {
          const json::Value* value = info.find(key);
          if (!value || !value->isNumber() || !(value->asNumber() > 0)) continue;
          (*json::mutableObject(clip))[key] = *value;
          ops_.push_back(json::Object{{"op", "set"}, {"path", "layers/" + text(layer.find("id")) + "/clips/" + deck + "/" + clipId + "/" + key}, {"value", *value}});
          any = true;
        }
        if (any) {
          const bool settling = historyTimer_.isActive();
          emit slotsChanged();
          emit edited();
          if (!settling) amendHistory();  // part of placing the file
        }
        return;
      }
    }
  }
}

std::string ProjectState::placeMedia(const std::string& layerId, int column, const std::string& kind, const std::string& path, const std::string& name, QString* error, double sequenceFps) {
  auto fail = [&](const QString& message) { if (error) *error = message; return std::string(); };
  if (kind != "image" && kind != "video" && kind != "audio") return fail(tr("That file is not an image, a movie or a sound."));
  if (!slotsOf(layerId) || column < 0 || column >= columns()) return fail(tr("This layer has no empty slot. Add a deck or clear a slot."));
  if (!editable(layerId, column, error)) return {};
  const json::Value kindValue(kind);
  json::Object described{{"name", name}, {"path", path}};
  if (sequenceFps > 0) described["sequenceFps"] = sequenceFps;
  const json::Value options = described;
  const json::Value clip = logic::createClip(&kindValue, &options);
  setSlot(layerId, column, clip);
  return text(clip.find("id"));
}

int ProjectState::firstEmptySlot(const std::string& layerId) const {
  const json::Value* found = layer(layerId);
  if (!found) return -1;
  for (int column = 0; column < columns(); ++column) if (!clipAt(*found, column)) return column;
  return -1;
}

std::vector<json::Value> ProjectState::mediaClips() const {
  std::vector<json::Value> out;
  const json::Value* layers = project_.find("layers");
  if (!layers || !layers->isArray()) return out;
  for (const json::Value& layer : layers->asArray()) {
    const json::Value* clips = layer.find("clips");
    if (!clips || !clips->isObject()) continue;
    for (const auto& [deck, row] : clips->asObject()) {
      (void)deck;
      if (!row.isArray()) continue;
      for (const json::Value& clip : row.asArray()) {
        const std::string kind = text(clip.find("kind")), path = text(clip.find("path"));
        if ((kind == "image" || kind == "video" || kind == "audio") && !path.empty())
        {
          json::Object item{{"id", text(clip.find("id"))}, {"kind", kind}, {"path", path}, {"name", text(clip.find("name"))}};
          if (const json::Value* fps = clip.find("sequenceFps"); fps && fps->isNumber() && fps->asNumber() > 0) item["sequenceFps"] = *fps;
          out.push_back(item);
        }
      }
    }
  }
  return out;
}

void ProjectState::removeClip(const std::string& layerId, int column) {
  // One that is on every deck is stored in another one, perhaps.
  const json::Value* owner = layer(layerId);
  const json::Value* shown = owner ? clipAt(*owner, column) : nullptr;
  if (!shown || !editable(layerId, -1, nullptr)) return;
  if (const std::string id = text(shown->find("id")), deck = deckOf(layerId, id); deck != selectedDeckId()) {
    if (activeClip(layerId) == id) stopLayer(layerId);
    structural([&] {
      json::Value* row = resolveMutable("layers/" + layerId + "/clips/" + deck);
      if (row && row->isArray()) for (json::Value& clip : *json::mutableArray(*row)) if (clip.isObject() && text(clip.find("id")) == id) clip = json::Value();
      return std::string();
    });
    emit slotsChanged();
    return;
  }
  json::Array* row = slotsOf(layerId);
  if (!row || column < 0 || column >= static_cast<int>(row->size()) || !(*row)[static_cast<std::size_t>(column)].isObject()) return;
  setSlot(layerId, column, json::Value());
}

json::Value* ProjectState::resolveMutable(const std::string& path) {
  json::Value* node = &project_;
  std::size_t start = 0;
  while (node && start <= path.size()) {
    const std::size_t end = path.find('/', start);
    const std::string segment = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (segment.empty()) return nullptr;
    if (json::Object* object = json::mutableObject(*node)) {
      const auto found = object->find(segment);
      node = found != object->end() ? &found->second : nullptr;
    } else if (json::Array* array = json::mutableArray(*node)) {
      json::Value* match = nullptr;
      for (json::Value& item : *array) if (text(item.find("id")) == segment) { match = &item; break; }
      if (!match && !segment.empty() && segment.find_first_not_of("0123456789") == std::string::npos) {
        const std::size_t index = std::stoul(segment);
        if (index < array->size()) match = &(*array)[index];
      }
      node = match;
    } else {
      node = nullptr;
    }
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return node;
}

const json::Value* ProjectState::resolve(const std::string& path) const { return const_cast<ProjectState*>(this)->resolveMutable(path); }

namespace {
const char* listOf(bool audio) { return audio ? "audioEffects" : "effects"; }
}  // namespace

const json::Value* ProjectState::ownerValue(const std::string& owner) const { return owner.empty() ? &project_ : resolve(owner); }

void ProjectState::setOwnerValue(const std::string& owner, const std::string& key, const json::Value& value) {
  json::Value* found = owner.empty() ? &project_ : resolveMutable(owner);
  if (!found || !found->isObject()) return;
  (*json::mutableObject(*found))[key] = value;
  ops_.push_back(json::Object{{"op", "set"}, {"path", under(owner, key)}, {"value", value}});
  emit edited();
}

void ProjectState::setOwnerProperty(const std::string& owner, const std::string& scope, const std::string& key, const json::Value& value) {
  json::Value* found = owner.empty() ? &project_ : resolveMutable(owner);
  if (!found || !found->isObject()) return;
  const json::Value* dials = found->find("dashboard");
  const std::string before = dials ? json::serialize(*dials) : std::string();
  (*json::mutableObject(*found))[key] = value;
  ops_.push_back(json::Object{{"op", "set"}, {"path", under(owner, key)}, {"value", value}});
  logic::syncDashboard(*found, scope, json::Value(key));
  if (dials = found->find("dashboard"); dials && json::serialize(*dials) != before)
    ops_.push_back(json::Object{{"op", "set"}, {"path", under(owner, "dashboard")}, {"value", json::parse(json::serialize(*dials))}});
  emit edited();
}

void ProjectState::setSourceParam(const std::string& clipPath, const std::string& key, const json::Value& value) {
  json::Value* clip = resolveMutable(clipPath);
  if (!clip || !clip->isObject()) return;
  json::Value& params = (*json::mutableObject(*clip))["params"];
  if (!params.isObject()) params = json::Object{};
  (*json::mutableObject(params))[key] = value;
  ops_.push_back(json::Object{{"op", "set"}, {"path", clipPath + "/params/" + key}, {"value", value}});
  emit edited();
}

void ProjectState::assignDial(const std::string& owner, const std::string& scope, int index, const std::string& key) {
  json::Value* found = owner.empty() ? &project_ : resolveMutable(owner);
  if (!found || !found->isObject() || index < 0 || index > 7) return;
  if (key.empty()) {
    json::Value dials = logic::normalizeDashboard(found->find("dashboard"), scope);
    (*json::mutableArray(dials))[static_cast<std::size_t>(index)] = json::Object{{"key", json::Value()}, {"value", 0}};
    (*json::mutableObject(*found))["dashboard"] = dials;
  } else if (!logic::assignDashboard(*found, scope, json::Value(index), json::Value(key))) return;
  ops_.push_back(json::Object{{"op", "set"}, {"path", under(owner, "dashboard")}, {"value", json::parse(json::serialize(*found->find("dashboard")))}});
  emit edited();
}

void ProjectState::turnDial(const std::string& owner, const std::string& scope, int index, double value) {
  json::Value* found = owner.empty() ? &project_ : resolveMutable(owner);
  if (!found || !found->isObject() || index < 0 || index > 7) return;
  if (logic::moveDashboard(*found, scope, json::Value(index), json::Value(value))) {
    const std::string key = text(found->find("dashboard")->asArray()[static_cast<std::size_t>(index)].find("key"));
    ops_.push_back(json::Object{{"op", "set"}, {"path", under(owner, key)}, {"value", *found->find(key)}});
  } else {
    // A dial without a parameter still drives "Dashboard" animations.
    json::Value dials = found->find("dashboard") ? *found->find("dashboard") : logic::normalizeDashboard(nullptr, scope);
    json::Array* list = json::mutableArray(dials);
    if (!list || index >= static_cast<int>(list->size()) || !json::mutableObject((*list)[static_cast<std::size_t>(index)])) return;
    (*json::mutableObject((*list)[static_cast<std::size_t>(index)]))["value"] = value;
    (*json::mutableObject(*found))["dashboard"] = dials;
  }
  const json::Value& dials = *found->find("dashboard");
  ops_.push_back(json::Object{{"op", "set"}, {"path", under(owner, "dashboard")}, {"value", json::parse(json::serialize(dials))}});
  emit edited();
}

QString ProjectState::setPersistent(const std::string& clipId, bool on) {
  return structural([&] { return logic::setPersistent(project_, json::Value(clipId), on).isNull() ? std::string("This clip cannot be on every deck.") : std::string(); });
}

void ProjectState::setCompositionSize(int width, int height) {
  structural([&] {
    json::Object& project = *json::mutableObject(project_);
    project["width"] = std::clamp(width, 64, 8192);
    project["height"] = std::clamp(height, 64, 8192);
    return std::string();
  });
}

std::optional<double> ProjectState::clipPosition(const std::string& layerId, const std::string& clipId) {
  bind();
  const json::Value state = transport_.getState(layerId);
  if (!state.isObject() || text(state.find("clipId")) != clipId) return std::nullopt;
  const json::Value* position = state.find("position");
  return position && position->isNumber() ? std::optional(position->asNumber()) : std::nullopt;
}

void ProjectState::seek(const std::string& layerId, double position) {
  bind();
  transport_.seek(layerId, position);
}

void ProjectState::cue(const std::string& layerId, int index) {
  bind();
  transport_.cue(layerId, json::Value(index));
}

void ProjectState::setCue(const std::string& layerId, const std::string& clipId, int index) {
  bind();
  if (text(transport_.getState(layerId).find("clipId")) != clipId || !transport_.setCue(layerId, json::Value(index))) return;
  const std::string path = clipPath(layerId, clipId) + "/cues";
  if (const json::Value* cues = resolve(path)) ops_.push_back(json::Object{{"op", "set"}, {"path", path}, {"value", json::parse(json::serialize(*cues))}});
  emit edited();
}

json::Array* ProjectState::effectsOf(const std::string& owner, bool audio) {
  json::Value* found = owner.empty() ? &project_ : resolveMutable(owner);
  if (!found || !found->isObject()) return nullptr;
  json::Value* effects = const_cast<json::Value*>(found->find(listOf(audio)));
  return effects ? json::mutableArray(*effects) : nullptr;
}

const json::Value* ProjectState::effect(const std::string& owner, const std::string& effectId, bool audio) const {
  const json::Value* found = ownerValue(owner);
  const json::Value* effects = found ? found->find(listOf(audio)) : nullptr;
  if (!effects || !effects->isArray()) return nullptr;
  for (const json::Value& item : effects->asArray()) if (text(item.find("id")) == effectId) return &item;
  return nullptr;
}

std::string ProjectState::addEffect(const std::string& owner, const std::string& type, QString* error, bool audio) {
  json::Array* effects = effectsOf(owner, audio);
  const json::Value* definition = logic::Registry::instance().definition(audio ? logic::Registry::Kind::AudioEffect : logic::Registry::Kind::Effect, type);
  const double limit = logic::modelConstants().find("LIMITS")->find("effects")->asNumber();
  auto fail = [&](const QString& message) { if (error) *error = message; return std::string(); };
  if (!effects) return fail(tr("Select a layer or clip first."));
  if (!definition) return fail(tr("That effect is not available."));
  if (static_cast<double>(effects->size()) >= limit) return fail(tr("Effect stack limit reached."));
  const std::string id = logic::modelUid("effect");
  json::Value effect = json::Object{{"id", id}, {"type", type}, {"enabled", true},
                                    {"params", logic::normalizeDefinitionParams(definition, nullptr)}, {"animations", json::Object{}}};
  if (!audio) {
    (*json::mutableObject(effect))["opacity"] = 1;
    (*json::mutableObject(effect))["blend"] = "normal";
  }
  effects->push_back(effect);
  // The operation carries its own copy: later edits change the project's in place.
  ops_.push_back(json::Object{{"op", "insert"}, {"path", under(owner, listOf(audio))}, {"value", json::parse(json::serialize(effect))}});
  emit edited();
  return id;
}

void ProjectState::removeEffect(const std::string& owner, const std::string& effectId, bool audio) {
  json::Array* effects = effectsOf(owner, audio);
  if (!effects) return;
  const auto found = std::find_if(effects->begin(), effects->end(), [&](const json::Value& item) { return text(item.find("id")) == effectId; });
  if (found == effects->end()) return;
  effects->erase(found);
  ops_.push_back(json::Object{{"op", "remove"}, {"path", under(owner, listOf(audio)) + "/" + effectId}});
  emit edited();
}

void ProjectState::moveEffect(const std::string& owner, const std::string& effectId, int index, bool audio) {
  json::Array* effects = effectsOf(owner, audio);
  if (!effects || index < 0) return;
  const auto found = std::find_if(effects->begin(), effects->end(), [&](const json::Value& item) { return text(item.find("id")) == effectId; });
  if (found == effects->end()) return;
  json::Value moving = *found;
  effects->erase(found);
  const std::size_t at = std::min(static_cast<std::size_t>(index), effects->size());
  effects->insert(effects->begin() + static_cast<std::ptrdiff_t>(at), moving);
  ops_.push_back(json::Object{{"op", "move"}, {"path", under(owner, listOf(audio)) + "/" + effectId}, {"index", static_cast<double>(at)}});
  emit edited();
}

void ProjectState::setEffectValue(const std::string& owner, const std::string& effectId, const std::string& key, const json::Value& value, bool audio) {
  json::Array* effects = effectsOf(owner, audio);
  if (!effects) return;
  for (json::Value& item : *effects) {
    if (text(item.find("id")) != effectId) continue;
    (*json::mutableObject(item))[key] = value;
    ops_.push_back(json::Object{{"op", "set"}, {"path", under(owner, listOf(audio)) + "/" + effectId + "/" + key}, {"value", value}});
    emit edited();
    return;
  }
}

void ProjectState::setEffectParam(const std::string& owner, const std::string& effectId, const std::string& key, const json::Value& value, bool audio) {
  json::Array* effects = effectsOf(owner, audio);
  if (!effects) return;
  for (json::Value& item : *effects) {
    if (text(item.find("id")) != effectId) continue;
    json::Value* params = const_cast<json::Value*>(item.find("params"));
    if (!params || !params->isObject()) return;
    (*json::mutableObject(*params))[key] = value;
    ops_.push_back(json::Object{{"op", "set"}, {"path", under(owner, listOf(audio)) + "/" + effectId + "/params/" + key}, {"value", value}});
    emit edited();
    return;
  }
}

void ProjectState::setShortcuts(const json::Array& shortcuts) {
  (*json::mutableObject(project_))["shortcuts"] = shortcuts;
  ops_.push_back(json::Object{{"op", "set"}, {"path", "shortcuts"}, {"value", json::parse(json::serialize(json::Value(shortcuts)))}});
  emit edited();
}

std::vector<logic::ShortcutAction> ProjectState::handleKey(const QString& code, bool shift, bool ctrl, bool alt, bool down, bool repeat, bool* handled) {
  const logic::ShortcutSelection selection = this->selection();
  const auto outcome = shortcuts_.handleKey(project_, code.toStdString(), shift, ctrl, alt, down, repeat, selection, std::to_string(++keyCount_));
  if (handled) *handled = outcome.handled;
  for (const auto& write : outcome.writes) ops_.push_back(json::Object{{"op", "set"}, {"path", write.patchPath}, {"value", write.value}});
  if (!outcome.writes.empty()) emit edited();
  return outcome.actions;
}

const json::Value* ProjectState::animation(const std::string& owner, const std::string& key) const {
  const json::Value* found = owner.empty() ? &project_ : resolve(owner);
  const json::Value* animations = found && found->isObject() ? found->find("animations") : nullptr;
  const json::Value* item = animations && animations->isObject() ? animations->find(key) : nullptr;
  return item && item->isObject() ? item : nullptr;
}

double ProjectState::animationPosition(const std::string& owner, const std::string& key) const {
  const auto id = animationIds_.find(owner + "|" + key);
  return id == animationIds_.end() ? 0 : animator_.phase(id->second);
}

double ProjectState::animationLevel(const std::string& owner, const std::string& key) const {
  const auto id = animationIds_.find(owner + "|" + key);
  return id == animationIds_.end() ? 0 : animator_.level(id->second);
}

const std::vector<double>* ProjectState::spectrumFor(const std::string& owner, const std::string& source) const {
  // layers/<id>, layers/<id>/clips/<deck>/<id>, groups/<id>; an effect hears what its owner does.
  std::vector<std::string> parts;
  for (std::size_t start = 0; start < owner.size();) {
    const std::size_t end = std::min(owner.find('/', start), owner.size());
    parts.push_back(owner.substr(start, end - start));
    start = end + 1;
  }
  std::string id;
  if (source == "group" && parts.size() > 1 && parts[0] == "groups") id = parts[1];
  else if (source == "layer" && parts.size() > 1 && parts[0] == "layers") id = parts[1];
  else if (source == "clip" && parts.size() > 4 && parts[2] == "clips") id = parts[4];
  const auto found = spectra_.bands.find(source + "|" + id);
  return found == spectra_.bands.end() ? nullptr : &found->second;
}

void ProjectState::setAnimation(const std::string& owner, const std::string& key, const json::Value& animation, bool restart) {
  json::Value* found = owner.empty() ? &project_ : resolveMutable(owner);
  json::Object* object = found ? json::mutableObject(*found) : nullptr;
  if (!object) return;
  json::Value& animations = (*object)["animations"];
  if (!animations.isObject()) animations = json::Object{};
  const std::string path = (owner.empty() ? std::string() : owner + "/") + "animations/" + key;
  if (animation.isNull()) {
    if (!json::mutableObject(animations)->erase(key)) return;
    ops_.push_back(json::Object{{"op", "remove"}, {"path", path}});
  } else {
    (*json::mutableObject(animations))[key] = animation;
    ops_.push_back(json::Object{{"op", "set"}, {"path", path}, {"value", json::parse(json::serialize(animation))}});
  }
  if (restart)
    if (const auto id = animationIds_.find(owner + "|" + key); id != animationIds_.end()) animator_.reset(id->second);
  emit edited();
}

// Animated values for this frame: applyAnimations on a copy of the project
// (the stored values stay as they are), read back at each animation's patch path.
json::Value ProjectState::animatedParams(const json::Value& frames, double dt, double beat) {
  // Owners in the order applyAnimations walks them, with their patch paths.
  struct Owner { std::string path, scope; json::Value* value; };
  auto owners = [&](json::Value& project) {
    std::vector<Owner> out;
    auto withEffects = [&](const std::string& path, const std::string& scope, json::Value& value) {
      out.push_back({path, scope, &value});
      for (const bool audio : {false, true})
        if (json::Value* effects = const_cast<json::Value*>(value.find(listOf(audio))); effects && effects->isArray())
          for (json::Value& effect : *json::mutableArray(*effects))
            out.push_back({under(path, listOf(audio)) + "/" + text(effect.find("id")), audio ? "audiofx" : "effect", &effect});
    };
    withEffects("", "composition", project);
    if (json::Value* groups = const_cast<json::Value*>(project.find("groups")); groups && groups->isArray())
      for (json::Value& group : *json::mutableArray(*groups)) withEffects("groups/" + text(group.find("id")), "group", group);
    json::Value* layers = const_cast<json::Value*>(project.find("layers"));
    if (!layers || !layers->isArray()) return out;
    for (json::Value& layer : *json::mutableArray(*layers)) {
      const std::string layerPath = "layers/" + text(layer.find("id"));
      withEffects(layerPath, "layer", layer);
      json::Value* decks = const_cast<json::Value*>(layer.find("clips"));
      if (!decks || !decks->isObject() || !frames.isArray()) continue;
      for (auto& [deck, row] : *json::mutableObject(*decks))
        if (json::Array* clips = json::mutableArray(row))
          for (json::Value& clip : *clips) {
            if (!clip.isObject()) continue;
            const std::string id = text(clip.find("id"));
            const bool playing = std::any_of(frames.asArray().begin(), frames.asArray().end(), [&](const json::Value& f) { return text(f.find("clipId")) == id; });
            if (playing) withEffects(layerPath + "/clips/" + deck + "/" + id, "clip", clip);
          }
    }
    return out;
  };
  json::Value copy = json::parse(json::serialize(project_));
  bool any = false, analysed = false;
  for (const Owner& owner : owners(copy)) {
    json::Value* animations = const_cast<json::Value*>(owner.value->find("animations"));
    if (!animations || !animations->isObject()) continue;
    for (auto& [key, item] : *json::mutableObject(*animations)) {
      auto [slot, created] = animationIds_.try_emplace(owner.path + "|" + key, static_cast<int>(animationIds_.size()) + 1);
      if (item.isObject()) {
        (*json::mutableObject(item))["$animation"] = slot->second;
        any = true;
        analysed = analysed || text(item.find("mode")) == "fft";
      }
    }
  }
  json::Object params;
  spectrumRequests_.clear();
  if (!any) return params;
  if (analysed) spectrumRequests_ = logic::animationSpectrumRequests(copy, frames);
  logic::applyAnimations(copy, frames, animator_, dt, beat, spectra_);
  for (const Owner& owner : owners(copy)) {
    const json::Value* animations = owner.value->find("animations");
    if (!animations || !animations->isObject()) continue;
    for (const auto& [key, item] : animations->asObject()) {
      std::string valueKey = key;
      if ((owner.scope == "effect" || owner.scope == "audiofx") && key != "opacity" && key != "enabled") valueKey = "params/" + key;
      else if (owner.scope == "clip" && key.rfind("source.", 0) == 0) valueKey = "params/" + key.substr(7);
      const std::string path = (owner.path.empty() ? std::string() : owner.path + "/") + valueKey;
      // Read from the animated copy.
      const json::Value* animated = owner.value;
      for (std::size_t start = 0; animated && start < valueKey.size();) {
        const std::size_t end = valueKey.find('/', start);
        const std::string part = valueKey.substr(start, end == std::string::npos ? std::string::npos : end - start);
        animated = animated->isObject() ? animated->find(part) : nullptr;
        if (end == std::string::npos) break;
        start = end + 1;
      }
      if (animated) params[path] = *animated;
    }
  }
  return params;
}

void ProjectState::queueWrites(const logic::ShortcutOutcome& outcome) {
  for (const auto& write : outcome.writes) ops_.push_back(json::Object{{"op", "set"}, {"path", write.patchPath}, {"value", write.value}});
  if (!outcome.writes.empty()) emit edited();
}

std::vector<logic::ShortcutAction> ProjectState::handleOsc(const std::string& address, const json::Value& args, bool* handled) {
  const auto outcome = shortcuts_.handleOsc(project_, address, args, selection());
  if (handled) *handled = outcome.handled;
  queueWrites(outcome);
  return outcome.actions;
}

std::vector<logic::ShortcutAction> ProjectState::handleMidi(const std::vector<std::uint8_t>& data, const std::string& device, bool* handled) {
  const auto outcome = shortcuts_.handleMidi(project_, data, device, selection());
  if (handled) *handled = outcome.handled;
  queueWrites(outcome);
  return outcome.actions;
}

std::vector<logic::ShortcutEngine::Feedback> ProjectState::midiFeedback(const std::function<bool(const std::string&)>& actionState) {
  return shortcuts_.feedback(project_, selection(), actionState);
}

void ProjectState::setCompositionValue(const std::string& key, const json::Value& value) {
  (*json::mutableObject(project_))[key] = value;
  ops_.push_back(json::Object{{"op", "set"}, {"path", key}, {"value", value}});
  emit edited();
}

std::vector<logic::ShortcutAction> ProjectState::handleDmx(int universe, const std::vector<std::uint8_t>& data) {
  const auto outcome = shortcuts_.handleDmx(project_, universe, data, selection());
  queueWrites(outcome);
  return outcome.actions;
}

bool ProjectState::applyOscControl(const json::Value& message, double now, std::string* selectLayer, std::string* selectClip) {
  bind();
  json::Object states;
  if (const json::Value* layers = project_.find("layers"); layers && layers->isArray())
    for (const json::Value& layer : layers->asArray()) {
      const std::string id = text(layer.find("id"));
      states[id] = transport_.getState(id);
    }
  const json::Value context = json::Object{{"transport", true}, {"states", states},
                                           {"callbacks", json::Object{{"triggerClip", true}, {"triggerColumn", true}, {"selectLayer", true}, {"selectClip", true},
                                                                      {"stopLayer", true}, {"releaseClip", true}}}};
  const std::string before = json::serialize(project_);
  const json::Value result = logic::applyOSC(project_, message, context);
  const json::Value* handled = result.find("handled");
  if (!handled || !handled->isBool() || !handled->asBool()) return false;
  bool playback = false;
  for (const json::Value& action : result.find("actions")->asArray()) {
    const json::Array& a = action.asArray();
    const std::string kind = text(&a[0]);
    auto at = [&](std::size_t i) -> const json::Value& { static const json::Value none; return i < a.size() ? a[i] : none; };
    if (kind == "triggerColumn") {
      triggerColumn(static_cast<int>(at(1).asNumber()), now);
      playback = true;
    } else if (kind == "triggerClip") {
      transport_.triggerRouted(text(&at(1)), text(&at(2)), now, json::Object{});
      playback = true;
    } else if (kind == "stopLayer") { transport_.stop(text(&at(1))); playback = true; }
    else if (kind == "releaseClip") { transport_.release(text(&at(1)), text(&at(2)), nullptr); playback = true; }
    else if (kind == "seek") transport_.seek(text(&at(1)), at(2).isNumber() ? at(2).asNumber() : 0);
    else if (kind == "selectLayer" && selectLayer) *selectLayer = text(&at(1));
    else if (kind == "selectClip" && selectClip) *selectClip = text(&at(1));
  }
  if (playback) emit playbackChanged();
  // The port edits the project in place: send it whole when anything changed.
  if (json::serialize(project_) != before) {
    ops_.clear();
    emit structureChanged();
    emit projectChanged();
  }
  return true;
}

std::vector<json::Value> ProjectState::takeOps() {
  std::vector<json::Value> out;
  out.swap(ops_);
  return out;
}

json::Value ProjectState::transportFrame(double now) {
  bind();
  json::Value frames = transport_.tick(now);
  params_ = animatedParams(frames, lastFrame_ < 0 ? 0 : std::max(0.0, now - lastFrame_), transport_.beat());
  lastFrame_ = now;
  transport_.describe(frames);
  const json::Value* bpm = project_.find("bpm");
  const json::Value* paused = project_.find("paused");
  return json::Object{{"stamp", now * 1000.0}, {"beat", transport_.beat()}, {"bpm", bpm ? *bpm : json::Value(120)},
                      {"paused", paused && paused->isBool() && paused->asBool()}, {"voices", frames}, {"params", params_}};
}

}  // namespace prism::ui
