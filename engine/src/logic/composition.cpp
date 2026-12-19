#include "logic/composition.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "logic/model.h"
#include "logic/registry.h"

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr int kLayers = 32, kDecks = 32, kColumns = 64, kClips = 4096, kGroups = 16;

[[noreturn]] void rangeError(const std::string& message) { throw ModelError("RangeError", message); }
Object& obj(Value& v) { return *json::mutableObject(v); }
Array& arr(Value& v) { return *json::mutableArray(v); }
Value* field(Value& object, const std::string& key) {
  Object* o = json::mutableObject(object);
  if (!o) return nullptr;
  const auto found = o->find(key);
  return found != o->end() ? &found->second : nullptr;
}
const Value* field(const Value& object, const std::string& key) { return object.isObject() ? object.find(key) : nullptr; }
Value& ensure(Value& object, const std::string& key) { return obj(object)[key]; }
bool strictEqual(const Value* a, const Value* b) {
  if (!a || !b) return !a && !b;
  if (a->isNumber() && b->isNumber()) return a->asNumber() == b->asNumber();
  if (a->isString() && b->isString()) return a->asString() == b->asString();
  if (a->isBool() && b->isBool()) return a->asBool() == b->asBool();
  if (a->isNull() && b->isNull()) return true;
  if (a->isObject() && b->isObject()) return &a->asObject() == &b->asObject();
  if (a->isArray() && b->isArray()) return &a->asArray() == &b->asArray();
  return false;
}
bool truthy(const Value* v) {
  if (!v || v->isNull()) return false;
  if (v->isBool()) return v->asBool();
  if (v->isNumber()) return v->asNumber() != 0 && !std::isnan(v->asNumber());
  if (v->isString()) return !v->asString().empty();
  return true;
}
std::string text(const Value* v) { return v && v->isString() ? v->asString() : ""; }
// Identity of a JSON object: its storage (copies of a Value share it).
const void* identity(const Value& v) { return v.isObject() ? static_cast<const void*>(&v.asObject()) : nullptr; }
bool isInteger(const Value* v) { return v && v->isNumber() && std::isfinite(v->asNumber()) && v->asNumber() == std::floor(v->asNumber()); }
std::string formatNumber(double value) { return json::serialize(Value(value)); }

Array& layersOf(Value& project) { return arr(*field(project, "layers")); }
Array& decksOf(Value& project) { return arr(*field(project, "decks")); }

std::size_t indexOf(Array& items, const Value* id, const std::string& label) {
  for (std::size_t i = 0; i < items.size(); ++i) if (strictEqual(field(items[i], "id"), id)) return i;
  rangeError(label + " does not exist.");
}
double indexIn(const Value* index, double end, const std::string& label = "Position") {
  if (!isInteger(index) || index->asNumber() < 0 || index->asNumber() > end) rangeError(label + " must be between 0 and " + formatNumber(end) + ".");
  return index->asNumber();
}
// nameOf(): a trimmed non-empty string, at most 256 units, or the fallback.
std::string nameOf(const Value* value, const std::string& fallback) {
  if (!value || !value->isString()) return fallback;
  const std::string& s = value->asString();
  const auto space = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
  std::size_t begin = 0, end = s.size();
  while (begin < end && space(static_cast<unsigned char>(s[begin]))) begin++;
  while (end > begin && space(static_cast<unsigned char>(s[end - 1]))) end--;
  if (begin == end) return fallback;
  return sliceUtf16(s.substr(begin, end - begin), 256);
}

// The clip row of a layer for a deck (layer.clips[deckId]), created when missing.
Value& row(Value& layer, const std::string& deckId) {
  Value& clips = ensure(layer, "clips");
  if (!clips.isObject()) clips = Object{};
  Value& slots = obj(clips)[deckId];
  if (!slots.isArray()) slots = Array{};
  return slots;
}
Value* rowIfAny(Value& layer, const std::string& deckId) {
  Value* clips = field(layer, "clips");
  if (!clips || !clips->isObject()) return nullptr;
  Value* slots = field(*clips, deckId);
  return slots && slots->isArray() ? slots : nullptr;
}

struct Row { Value* layer; std::string deckId; };
std::vector<Row> rows(Value& project) {
  std::vector<Row> out;
  for (Value& layer : layersOf(project))
    for (Value& deck : decksOf(project)) out.push_back({&layer, text(field(deck, "id"))});
  return out;
}

void alignRows(Value& project, double count) {
  for (const Row& r : rows(project)) {
    Array& slots = arr(row(*r.layer, r.deckId));
    while (slots.size() < count) slots.push_back(Value());
  }
  obj(project)["columns"] = count;
}

std::size_t clipTotal(Value& project) {
  std::size_t count = 0;
  for (const Row& r : rows(project))
    if (Value* slots = rowIfAny(*r.layer, r.deckId)) for (const Value& clip : slots->asArray()) if (truthy(&clip)) count++;
  return count;
}

Value cloneClip(const Value& clip, bool freshIds) {
  Value copy = createClip(field(clip, "kind"), &clip);
  if (freshIds) {
    Object& c = obj(copy);
    c["persistent"] = false;
    c["id"] = modelUid("clip");
    if (c["audio"].isObject()) obj(c["audio"])["id"] = modelUid("audio");
    if (c["mask"].isObject()) obj(c["mask"])["id"] = modelUid("mask");
    for (const char* list : {"effects", "audioEffects"})
      if (c[list].isArray()) for (Value& effect : arr(c[list])) if (effect.isObject()) obj(effect)["id"] = modelUid("effect");
  }
  return copy;
}

struct Slot {
  Value* layer;
  std::string deckId;
  std::size_t column;
  Value clip;  // a reference to the stored clip object, or null
};
Slot slotOf(Value& project, const Value& address) {
  if (!address.isObject()) throw ModelError("TypeError", "A clip slot address is required.");
  Array& layers = layersOf(project);
  Value& layer = layers[indexOf(layers, field(address, "layerId"), "Layer")];
  indexOf(decksOf(project), field(address, "deckId"), "Deck");
  const double column = indexIn(field(address, "column"), columnCount(project) - 1, "Column");
  const std::string deckId = text(field(address, "deckId"));
  Slot slot{&layer, deckId, static_cast<std::size_t>(column), Value()};
  if (Value* slots = rowIfAny(layer, deckId); slots && slot.column < slots->asArray().size()) {
    const Value& stored = slots->asArray()[slot.column];
    if (truthy(&stored)) slot.clip = stored;
  }
  return slot;
}
void put(const Slot& slot, const Value& clip) {
  Array& slots = arr(row(*slot.layer, slot.deckId));
  while (slots.size() <= slot.column) slots.push_back(Value());
  slots[slot.column] = clip;
}
bool coveredByPersistent(Value& project, const Slot& target) {
  const Value visible = visibleSlot(project, *field(*target.layer, "id"), Value(target.deckId), static_cast<double>(target.column));
  const Value* from = visible.find("persistentFrom");
  return truthy(from) && text(from) != target.deckId;
}

struct Run { std::size_t first, last; };
std::optional<Run> groupRun(Value& project, const Value* groupId) {
  std::optional<Run> run;
  Array& layers = layersOf(project);
  for (std::size_t i = 0; i < layers.size(); ++i)
    if (strictEqual(field(layers[i], "groupId"), groupId)) { if (!run) run = Run{i, i}; else run->last = i; }
  return run;
}
std::size_t positionOf(Array& items, const void* id) {
  for (std::size_t i = 0; i < items.size(); ++i) if (identity(items[i]) == id) return i;
  return items.size();
}
}  // namespace

double columnCount(const Value& project) {
  const Value* columns = field(project, "columns");
  double count = isInteger(columns) ? columns->asNumber() : 8;
  const Value* layers = field(project, "layers");
  const Value* decks = field(project, "decks");
  if (layers && layers->isArray() && decks && decks->isArray())
    for (const Value& layer : layers->asArray())
      for (const Value& deck : decks->asArray()) {
        const Value* clips = field(layer, "clips");
        const Value* slots = clips ? field(*clips, text(field(deck, "id"))) : nullptr;
        if (slots && slots->isArray()) count = std::max(count, static_cast<double>(slots->asArray().size()));
      }
  if (count < 1 || count > kColumns) rangeError("Column count must be between 1 and " + std::to_string(kColumns) + ".");
  return count;
}

double setColumnCount(Value& project, const Value& countValue) {
  const double count = indexIn(&countValue, kColumns, "Column count");
  if (!count) rangeError("A composition needs at least one column.");
  for (const Row& r : rows(project))
    if (Value* slots = rowIfAny(*r.layer, r.deckId)) {
      const Array& list = slots->asArray();
      for (std::size_t i = static_cast<std::size_t>(count); i < list.size(); ++i)
        if (truthy(&list[i])) rangeError("Columns contain clips. Remove those columns explicitly before reducing their count.");
    }
  for (const Row& r : rows(project)) {
    Array& slots = arr(row(*r.layer, r.deckId));
    slots.resize(std::min(slots.size(), static_cast<std::size_t>(count)));
    while (slots.size() < count) slots.push_back(Value());
  }
  obj(project)["columns"] = count;
  return count;
}

double insertColumn(Value& project, const Value* indexValue) {
  const double count = columnCount(project);
  const Value fallback(count);
  const double index = indexIn(indexValue && !indexValue->isNull() ? indexValue : &fallback, count, "Column");
  if (count >= kColumns) rangeError("A composition can have at most " + std::to_string(kColumns) + " columns.");
  alignRows(project, count);
  for (const Row& r : rows(project)) { Array& slots = arr(row(*r.layer, r.deckId)); slots.insert(slots.begin() + static_cast<std::ptrdiff_t>(index), Value()); }
  obj(project)["columns"] = count + 1;
  return index;
}

Value removeColumn(Value& project, const Value& indexValue) {
  const double count = columnCount(project);
  const double index = indexIn(&indexValue, count - 1, "Column");
  if (count == 1) rangeError("A composition needs at least one column.");
  alignRows(project, count);
  Array removed;
  for (const Row& r : rows(project)) {
    Array& slots = arr(row(*r.layer, r.deckId));
    const Value clip = slots[static_cast<std::size_t>(index)];
    slots.erase(slots.begin() + static_cast<std::ptrdiff_t>(index));
    if (truthy(&clip)) {
      removed.push_back(Object{{"layerId", *field(*r.layer, "id")}, {"deckId", r.deckId}, {"column", index}, {"clipId", *field(clip, "id")}});
      if (strictEqual(field(*r.layer, "activeClipId"), field(clip, "id"))) obj(*r.layer)["activeClipId"] = Value();
    }
  }
  obj(project)["columns"] = count - 1;
  return removed;
}

std::string addDeck(Value& project, const Value* name, const Value* indexValue) {
  Array& decks = decksOf(project);
  const Value fallback(static_cast<double>(decks.size()));
  const double index = indexIn(indexValue && !indexValue->isNull() ? indexValue : &fallback, static_cast<double>(decks.size()));
  if (decks.size() >= static_cast<std::size_t>(kDecks)) rangeError("A composition can have at most " + std::to_string(kDecks) + " decks.");
  const double count = columnCount(project);
  const std::string id = modelUid("deck");
  Value deck = Object{{"id", id}, {"name", nameOf(name, "Deck " + std::to_string(decks.size() + 1))}};
  alignRows(project, count);
  decks.insert(decks.begin() + static_cast<std::ptrdiff_t>(index), deck);
  for (Value& layer : layersOf(project)) {
    Array empty(static_cast<std::size_t>(count));
    row(layer, id) = empty;
  }
  return id;
}

std::string removeDeck(Value& project, const Value& deckId) {
  Array& decks = decksOf(project);
  const std::size_t index = indexOf(decks, &deckId, "Deck");
  if (decks.size() == 1) rangeError("A composition needs at least one deck.");
  const std::string id = text(field(decks[index], "id"));
  decks.erase(decks.begin() + static_cast<std::ptrdiff_t>(index));
  for (Value& layer : layersOf(project)) {
    if (Value* slots = rowIfAny(layer, id)) {
      const Value* active = field(layer, "activeClipId");
      for (const Value& clip : slots->asArray()) {
        const Value* cid = truthy(&clip) ? field(clip, "id") : nullptr;
        if (cid ? strictEqual(cid, active) : !active) { obj(layer)["activeClipId"] = Value(); break; }
      }
    }
    if (Value* clips = field(layer, "clips"); clips && clips->isObject()) obj(*clips).erase(id);
  }
  if (strictEqual(field(project, "selectedDeckId"), &deckId)) obj(project)["selectedDeckId"] = *field(decks[std::min(index, decks.size() - 1)], "id");
  return id;
}

std::string renameDeck(Value& project, const Value& deckId, const Value* name) {
  Array& decks = decksOf(project);
  Value& deck = decks[indexOf(decks, &deckId, "Deck")];
  obj(deck)["name"] = nameOf(name, text(field(deck, "name")));
  return text(field(deck, "id"));
}

namespace {
std::string moveItem(Array& items, const Value& id, const Value& targetIndex, const std::string& label) {
  const std::size_t source = indexOf(items, &id, label);
  const double target = indexIn(&targetIndex, static_cast<double>(items.size()) - 1);
  const Value item = items[source];
  items.erase(items.begin() + static_cast<std::ptrdiff_t>(source));
  items.insert(items.begin() + static_cast<std::ptrdiff_t>(target), item);
  return text(field(item, "id"));
}
}  // namespace

std::string moveDeck(Value& project, const Value& deckId, const Value& index) { return moveItem(decksOf(project), deckId, index, "Deck"); }

std::string addLayer(Value& project, const Value* name, const Value* indexValue) {
  Array& layers = layersOf(project);
  const Value fallback(static_cast<double>(layers.size()));
  const double index = indexIn(indexValue && !indexValue->isNull() ? indexValue : &fallback, static_cast<double>(layers.size()));
  if (layers.size() >= static_cast<std::size_t>(kLayers)) rangeError("A composition can have at most " + std::to_string(kLayers) + " layers.");
  const double count = columnCount(project);
  const Value layerName(nameOf(name, "Layer " + std::to_string(layers.size() + 1)));
  Value layer = createLayer(&layerName);
  alignRows(project, count);
  for (Value& deck : decksOf(project)) row(layer, text(field(deck, "id"))) = Array(static_cast<std::size_t>(count));
  const std::string id = text(field(layer, "id"));
  layersOf(project).insert(layersOf(project).begin() + static_cast<std::ptrdiff_t>(index), layer);
  return id;
}

std::string removeLayer(Value& project, const Value& layerId) {
  Array& layers = layersOf(project);
  const std::size_t index = indexOf(layers, &layerId, "Layer");
  if (layers.size() == 1) rangeError("A composition needs at least one layer.");
  const std::string id = text(field(layers[index], "id"));
  layers.erase(layers.begin() + static_cast<std::ptrdiff_t>(index));
  return id;
}

std::string moveLayer(Value& project, const Value& layerId, const Value& index) { return moveItem(layersOf(project), layerId, index, "Layer"); }

Value getSlot(Value& project, const Value& address) {
  const Slot slot = slotOf(project, address);
  return Object{{"layerId", *field(*slot.layer, "id")}, {"deckId", slot.deckId}, {"column", static_cast<double>(slot.column)}, {"clipId", slot.clip.isObject() ? *field(slot.clip, "id") : Value()}};
}

Value findClipSlot(const Value& project, const Value& clipId) {
  const Value* layers = field(project, "layers");
  const Value* decks = field(project, "decks");
  if (!layers || !decks) return Value();
  for (const Value& layer : layers->asArray())
    for (const Value& deck : decks->asArray()) {
      const Value* clips = field(layer, "clips");
      const Value* slots = clips ? field(*clips, text(field(deck, "id"))) : nullptr;
      if (!slots || !slots->isArray()) continue;
      const Array& list = slots->asArray();
      for (std::size_t i = 0; i < list.size(); ++i) {
        const Value* id = truthy(&list[i]) ? field(list[i], "id") : nullptr;
        if (id && strictEqual(id, &clipId)) return Object{{"layerId", *field(layer, "id")}, {"deckId", *field(deck, "id")}, {"column", static_cast<double>(i)}};
      }
    }
  return Value();
}

std::string moveClip(Value& project, const Value& from, const Value& to, bool swap) {
  Slot source = slotOf(project, from);
  Slot target = slotOf(project, to);
  if (!source.clip.isObject()) rangeError("The source clip slot is empty.");
  const std::string sourceId = text(field(source.clip, "id"));
  if (identity(*source.layer) == identity(*target.layer) && source.deckId == target.deckId && source.column == target.column) return sourceId;
  if (coveredByPersistent(project, target)) rangeError("The destination is covered by a persistent clip. Move the covered clip or turn off persistence first.");
  const bool sourceActive = strictEqual(field(*source.layer, "activeClipId"), field(source.clip, "id"));
  const bool targetActive = target.clip.isObject() && strictEqual(field(*target.layer, "activeClipId"), field(target.clip, "id"));
  put(source, swap ? target.clip : Value());
  put(target, source.clip);
  reconcilePersistent(project, target.clip.isObject() ? field(target.clip, "id") : nullptr);
  reconcilePersistent(project, field(source.clip, "id"));
  if (identity(*source.layer) == identity(*target.layer)) {
    if (!swap && targetActive) obj(*target.layer)["activeClipId"] = Value();
  } else {
    // An unrelated clip playing in the destination keeps playing; swapped active clips both migrate.
    if (sourceActive) obj(*source.layer)["activeClipId"] = Value();
    if (targetActive) obj(*target.layer)["activeClipId"] = Value();
    if (sourceActive && !truthy(field(*target.layer, "activeClipId"))) obj(*target.layer)["activeClipId"] = *field(source.clip, "id");
    if (swap && targetActive && !truthy(field(*source.layer, "activeClipId"))) obj(*source.layer)["activeClipId"] = *field(target.clip, "id");
  }
  return sourceId;
}

Value copyClip(Value& project, const Value& from, const std::string& mode) {
  const Slot slot = slotOf(project, from);
  if (!slot.clip.isObject()) rangeError("The source clip slot is empty.");
  return Object{{"version", 1}, {"mode", mode}, {"projectId", field(project, "id") ? *field(project, "id") : Value()}, {"clipId", *field(slot.clip, "id")},
                {"from", from.isObject() ? Value(from.asObject()) : Value(Object{})}, {"clip", cloneClip(slot.clip, false)}};
}

std::string pasteClip(Value& project, const Value& to, Value& clipboard) {
  const Slot target = slotOf(project, to);
  if (coveredByPersistent(project, target)) rangeError("The destination is covered by a persistent clip. Move the covered clip or turn off persistence first.");
  const Value* version = field(clipboard, "version");
  const std::string mode = text(field(clipboard, "mode"));
  const Value* clip = field(clipboard, "clip");
  const std::string kind = clip ? text(field(*clip, "kind")) : "";
  const std::vector<std::string> kinds{"audio", "video", "image", "source", "effect"};
  if (!clipboard.isObject() || !version || !version->isNumber() || version->asNumber() != 1 || (mode != "copy" && mode != "cut") || !truthy(clip) ||
      std::find(kinds.begin(), kinds.end(), kind) == kinds.end())
    throw ModelError("TypeError", "The clip clipboard is invalid.");
  const Value current = mode == "cut" && strictEqual(field(clipboard, "projectId"), field(project, "id")) ? findClipSlot(project, field(clipboard, "clipId") ? *field(clipboard, "clipId") : Value()) : Value();
  if (current.isObject()) {
    const std::string moved = moveClip(project, current, to, true);
    const Value slot = findClipSlot(project, Value(moved));
    const Slot place = slotOf(project, slot);
    obj(clipboard)["mode"] = "copy";
    obj(clipboard)["clip"] = cloneClip(place.clip, false);
    return moved;
  }
  if (!target.clip.isObject() && clipTotal(project) >= static_cast<std::size_t>(kClips)) rangeError("A composition can have at most " + std::to_string(kClips) + " clips.");
  Value copy = cloneClip(*clip, true);
  put(target, copy);
  if (target.clip.isObject() && strictEqual(field(target.clip, "id"), field(*target.layer, "activeClipId"))) obj(*target.layer)["activeClipId"] = Value();
  obj(clipboard)["mode"] = "copy";
  return text(field(copy, "id"));
}

void pruneGroups(Value& project) {
  Array kept;
  Value* groups = field(project, "groups");
  if (groups && groups->isArray())
    for (const Value& g : groups->asArray()) {
      const Value* id = field(g, "id");
      if (std::any_of(layersOf(project).begin(), layersOf(project).end(), [&](const Value& layer) { return strictEqual(field(layer, "groupId"), id); })) kept.push_back(g);
    }
  if (groups && groups->isArray()) { Array& list = arr(*groups); list = kept; } else obj(project)["groups"] = kept;
}

std::string setLayerGroup(Value& project, const Value& layerId, const Value& groupId) {
  Array& layers = layersOf(project);
  Value layer = layers[indexOf(layers, &layerId, "Layer")];  // shares the stored object
  const Value* groups = field(project, "groups");
  if (!groupId.isNull()) {
    bool exists = false;
    if (groups && groups->isArray()) for (const Value& g : groups->asArray()) if (strictEqual(field(g, "id"), &groupId)) exists = true;
    if (!exists) rangeError("Group does not exist.");
  }
  const std::string id = text(field(layer, "id"));
  if (strictEqual(field(layer, "groupId"), &groupId)) return id;
  const auto run = truthy(&groupId) ? groupRun(project, &groupId) : std::nullopt;
  obj(layer)["groupId"] = groupId;
  if (run) {
    layers.erase(layers.begin() + static_cast<std::ptrdiff_t>(positionOf(layers, identity(layer))));
    const auto again = groupRun(project, &groupId);
    layers.insert(layers.begin() + static_cast<std::ptrdiff_t>(again ? again->last + 1 : run->first), layer);
  } else if (!truthy(&groupId)) {
    // Leaving a group: step out above the group's remaining run.
    const std::size_t previous = positionOf(layers, identity(layer));
    std::vector<Value> neighbours;
    for (std::size_t i = 0; i < layers.size(); ++i) {
      if (identity(layers[i]) == identity(layer) || !truthy(field(layers[i], "groupId"))) continue;
      if (i + 1 == previous || i == previous + 1) neighbours.push_back(layers[i]);
    }
    if (neighbours.size() == 2 && strictEqual(field(neighbours[0], "groupId"), field(neighbours[1], "groupId"))) {
      layers.erase(layers.begin() + static_cast<std::ptrdiff_t>(previous));
      const Value neighbourGroup = *field(neighbours[0], "groupId");
      const auto remaining = groupRun(project, &neighbourGroup);
      layers.insert(layers.begin() + static_cast<std::ptrdiff_t>(remaining->last + 1), layer);
    }
  }
  pruneGroups(project);
  return id;
}

std::string createGroupForLayer(Value& project, const Value& layerId, const Value* name) {
  Value* groupsValue = field(project, "groups");
  if (!truthy(groupsValue)) { obj(project)["groups"] = Array{}; groupsValue = field(project, "groups"); }
  if (arr(*groupsValue).size() >= static_cast<std::size_t>(kGroups)) rangeError("A composition can have at most " + std::to_string(kGroups) + " groups.");
  const Value groupName(nameOf(name, "Group " + std::to_string(arr(*groupsValue).size() + 1)));
  Value group = createGroup(&groupName);
  const Value groupId = *field(group, "id");
  arr(*groupsValue).push_back(group);
  Array& layers = layersOf(project);
  Value layer = layers[indexOf(layers, &layerId, "Layer")];
  const Value previous = field(layer, "groupId") ? *field(layer, "groupId") : Value();
  obj(layer)["groupId"] = groupId;
  if (truthy(&previous)) {
    // Stepping out of the old group keeps both runs contiguous.
    obj(layer)["groupId"] = Value();
    setLayerGroup(project, layerId, Value());
    obj(layer)["groupId"] = groupId;
  }
  pruneGroups(project);
  return text(&groupId);
}

void ungroup(Value& project, const Value& groupId) {
  for (Value& layer : layersOf(project)) if (strictEqual(field(layer, "groupId"), &groupId)) obj(layer)["groupId"] = Value();
  pruneGroups(project);
}

std::string duplicateLayer(Value& project, const Value& layerId) {
  Array& layers = layersOf(project);
  const std::size_t index = indexOf(layers, &layerId, "Layer");
  if (layers.size() >= static_cast<std::size_t>(kLayers)) rangeError("A composition can have at most " + std::to_string(kLayers) + " layers.");
  const Value source = layers[index];
  const std::size_t count = clipTotal(project);
  std::size_t copies = 0;
  if (const Value* clips = field(source, "clips"); clips && clips->isObject())
    for (const auto& [deck, slots] : clips->asObject()) { (void)deck; if (slots.isArray()) for (const Value& clip : slots.asArray()) if (truthy(&clip)) copies++; }
  if (count + copies > static_cast<std::size_t>(kClips)) rangeError("A composition can have at most " + std::to_string(kClips) + " clips.");
  // structuredClone({ ...source, clips: undefined }): a deep copy of the rest.
  Object copy = json::parse(json::serialize(source)).asObject();
  copy.erase("clips");
  copy["id"] = modelUid("layer");
  copy["name"] = text(field(source, "name")) + " copy";
  copy["activeClipId"] = Value();
  copy["clips"] = Object{};
  Value layer(copy);
  if (Value* mask = field(layer, "mask"); mask && mask->isObject()) obj(*mask)["id"] = modelUid("mask");
  for (const char* list : {"effects", "audioEffects"})
    if (Value* items = field(layer, list); items && items->isArray()) for (Value& effect : arr(*items)) if (effect.isObject()) obj(effect)["id"] = modelUid("effect");
  for (Value& deck : decksOf(project)) {
    const std::string deckId = text(field(deck, "id"));
    Array out;
    const Value* clips = field(source, "clips");
    const Value* slots = clips ? field(*clips, deckId) : nullptr;
    if (slots && slots->isArray()) for (const Value& clip : slots->asArray()) out.push_back(truthy(&clip) ? cloneClip(clip, true) : Value());
    row(layer, deckId) = out;
  }
  layers.insert(layers.begin() + static_cast<std::ptrdiff_t>(index + 1), layer);
  return text(field(layer, "id"));
}

std::string clearLayerClips(Value& project, const Value& layerId) {
  Array& layers = layersOf(project);
  Value& layer = layers[indexOf(layers, &layerId, "Layer")];
  for (Value& deck : decksOf(project)) {
    const std::string deckId = text(field(deck, "id"));
    const std::size_t size = rowIfAny(layer, deckId) ? rowIfAny(layer, deckId)->asArray().size() : 0;
    row(layer, deckId) = Array(size);
  }
  obj(layer)["activeClipId"] = Value();
  return text(field(layer, "id"));
}

// ---- Persistent clips ----

namespace {
const Value* layerById(const Value& project, const Value& layerId) {
  const Value* layers = field(project, "layers");
  if (layers && layers->isArray()) for (const Value& layer : layers->asArray()) if (strictEqual(field(layer, "id"), &layerId)) return &layer;
  return nullptr;
}
const Value* storedClip(const Value& layer, const std::string& deckId, double column) {
  const Value* clips = field(layer, "clips");
  const Value* slots = clips ? field(*clips, deckId) : nullptr;
  if (!slots || !slots->isArray() || column < 0 || column >= slots->asArray().size() || column != std::floor(column)) return nullptr;
  const Value& clip = slots->asArray()[static_cast<std::size_t>(column)];
  return truthy(&clip) ? &clip : nullptr;
}
}  // namespace

Value persistentAt(const Value& project, const Value& layerId, double column) {
  const Value* layer = layerById(project, layerId);
  const Value* decks = field(project, "decks");
  if (!layer || !decks) return Value();
  for (const Value& deck : decks->asArray()) {
    const Value* clip = storedClip(*layer, text(field(deck, "id")), column);
    if (clip && truthy(field(*clip, "persistent"))) return Object{{"clipId", *field(*clip, "id")}, {"deckId", *field(deck, "id")}};
  }
  return Value();
}

Value visibleSlot(const Value& project, const Value& layerId, const Value& deckId, double column) {
  const Value* layer = layerById(project, layerId);
  const Value* stored = layer ? storedClip(*layer, text(&deckId), column) : nullptr;
  const Value persistent = persistentAt(project, layerId, column);
  const Value* persistentId = persistent.isObject() ? persistent.find("clipId") : nullptr;
  const Value clip = persistentId ? *persistentId : stored ? *field(*stored, "id") : Value();
  const bool covered = persistentId && stored && !strictEqual(field(*stored, "id"), persistentId);
  return Object{{"clipId", clip}, {"coveredId", covered ? *field(*stored, "id") : Value()}, {"persistentFrom", persistent.isObject() ? *persistent.find("deckId") : Value()}};
}

Value visibleClips(const Value& project, const Value& layerId, const Value& deckId) {
  const Value* columns = field(project, "columns");
  const double count = truthy(columns) && columns->isNumber() ? columns->asNumber() : 8;
  Array out;
  for (double column = 0; column < count; ++column) out.push_back(*visibleSlot(project, layerId, deckId, column).find("clipId"));
  return out;
}

Value setPersistent(Value& project, const Value& clipId, bool enabled) {
  for (Value& layer : layersOf(project))
    for (Value& deck : decksOf(project)) {
      const std::string deckId = text(field(deck, "id"));
      Value* slots = rowIfAny(layer, deckId);
      if (!slots) continue;
      Array& list = arr(*slots);
      for (std::size_t column = 0; column < list.size(); ++column) {
        if (!truthy(&list[column]) || !strictEqual(field(list[column], "id"), &clipId)) continue;
        Value clip = list[column];
        if (enabled)
          for (Value& other : decksOf(project)) {
            Value* otherSlots = rowIfAny(layer, text(field(other, "id")));
            if (!otherSlots || column >= otherSlots->asArray().size()) continue;
            Value& candidate = arr(*otherSlots)[column];
            if (truthy(&candidate) && identity(candidate) != identity(clip)) obj(candidate)["persistent"] = false;
          }
        obj(clip)["persistent"] = enabled;
        return *field(clip, "id");
      }
    }
  return Value();
}

// reconcilePersistent(project, preferredClip): only for a persistent clip.
void reconcilePersistent(Value& project, const Value* clipId) {
  if (!clipId) return;
  const Value slot = findClipSlot(project, *clipId);
  if (!slot.isObject()) return;
  const Slot place = slotOf(project, slot);
  if (!place.clip.isObject() || !truthy(field(place.clip, "persistent"))) return;
  setPersistent(project, *clipId, true);
}

}  // namespace prism::logic
