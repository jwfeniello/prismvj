// Composition editing (docs/cpp-port-plan.md, milestone 2A): ports of
// reference/composition.js (columns, decks, layers, clip slots, clipboard, groups)
// and reference/persistent-clips.js. They change a project document in place, as
// the JavaScript functions change the live project; clips, layers, decks and
// groups are passed and returned by id. Errors are ModelError (model.h).
#pragma once

#include <optional>
#include <string>

#include "protocol/json.h"

namespace prism::logic {

// Composition.
double columnCount(const json::Value& project);
double setColumnCount(json::Value& project, const json::Value& count);
double insertColumn(json::Value& project, const json::Value* index);
json::Value removeColumn(json::Value& project, const json::Value& index);  // [{ layerId, deckId, column, clipId }]
std::string addDeck(json::Value& project, const json::Value* name, const json::Value* index);
std::string removeDeck(json::Value& project, const json::Value& deckId);
std::string renameDeck(json::Value& project, const json::Value& deckId, const json::Value* name);
std::string moveDeck(json::Value& project, const json::Value& deckId, const json::Value& index);
std::string addLayer(json::Value& project, const json::Value* name, const json::Value* index);
std::string removeLayer(json::Value& project, const json::Value& layerId);
std::string moveLayer(json::Value& project, const json::Value& layerId, const json::Value& index);
json::Value getSlot(json::Value& project, const json::Value& address);  // { layerId, deckId, column, clipId }
json::Value findClipSlot(const json::Value& project, const json::Value& clipId);
std::string moveClip(json::Value& project, const json::Value& from, const json::Value& to, bool swap);
json::Value copyClip(json::Value& project, const json::Value& from, const std::string& mode = "copy");
std::string pasteClip(json::Value& project, const json::Value& to, json::Value& clipboard);
void pruneGroups(json::Value& project);
std::string setLayerGroup(json::Value& project, const json::Value& layerId, const json::Value& groupId);
std::string createGroupForLayer(json::Value& project, const json::Value& layerId, const json::Value* name);
void ungroup(json::Value& project, const json::Value& groupId);
std::string duplicateLayer(json::Value& project, const json::Value& layerId);
std::string clearLayerClips(json::Value& project, const json::Value& layerId);

// Persistent clips.
json::Value persistentAt(const json::Value& project, const json::Value& layerId, double column);  // { clipId, deckId } or null
json::Value visibleSlot(const json::Value& project, const json::Value& layerId, const json::Value& deckId, double column);  // { clipId, coveredId, persistentFrom }
json::Value visibleClips(const json::Value& project, const json::Value& layerId, const json::Value& deckId);  // clip ids or null
json::Value setPersistent(json::Value& project, const json::Value& clipId, bool enabled);  // clip id or null
void reconcilePersistent(json::Value& project, const json::Value* clipId);

}  // namespace prism::logic
