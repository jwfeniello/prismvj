// reference/composition.js on the C++ port (engine/src/logic/composition.cpp). Each
// call sends the project and merges the edited project back into the caller's
// object by id (merge.mjs), so edits stay in place; results that name a clip,
// layer, deck or group come back as the caller's objects.
import { call } from './binding.mjs';
// Loads the catalog (definitions, blend modes) that createLayer/createClip read.
import './model.mjs';
import { mergeProject, lookup } from './merge.mjs';

function run(method, project, ...args) {
  const reply = call('compositionCall', method, project, ...args);
  const pool = mergeProject(project, reply.project);
  return { reply, pool };
}
const object = (method, project, ...args) => { const { reply, pool } = run(method, project, ...args); return lookup(project, pool, reply.result); };
const value = (method, project, ...args) => run(method, project, ...args).reply.result;

export const columnCount = project => value('columnCount', project);
export const setColumnCount = (project, count) => value('setColumnCount', project, count);
export const insertColumn = (project, index) => value('insertColumn', project, index === undefined ? null : index);
export function removeColumn(project, index) {
  const { reply, pool } = run('removeColumn', project, index);
  return reply.result.map(({ clipId, ...slot }) => ({ ...slot, clip: pool.get(clipId) }));
}
export const addDeck = (project, name, index) => object('addDeck', project, name ?? null, index === undefined ? null : index);
export const removeDeck = (project, deckId) => object('removeDeck', project, deckId);
export const renameDeck = (project, deckId, name) => object('renameDeck', project, deckId, name ?? null);
export const moveDeck = (project, deckId, targetIndex) => object('moveDeck', project, deckId, targetIndex);
export const addLayer = (project, name, index) => object('addLayer', project, name ?? null, index === undefined ? null : index);
export const removeLayer = (project, layerId) => object('removeLayer', project, layerId);
export const moveLayer = (project, layerId, targetIndex) => object('moveLayer', project, layerId, targetIndex);
export function getSlot(project, address) {
  const { reply, pool } = run('getSlot', project, address);
  const { layerId, clipId, ...slot } = reply.result;
  return { layer: lookup(project, pool, layerId), ...slot, clip: clipId ? lookup(project, pool, clipId) : null };
}
export const findClipSlot = (project, clipId) => value('findClipSlot', project, clipId);
export const moveClip = (project, from, to, options = {}) => object('moveClip', project, from, to, options);
export const copyClip = (project, from) => value('copyClip', project, from);
export const cutClip = (project, from) => value('cutClip', project, from);
export function pasteClip(project, to, clipboard) {
  const { reply, pool } = run('pasteClip', project, to, clipboard);
  // The clipboard switches to copy mode in place, as in the original.
  if (clipboard && typeof clipboard === 'object' && reply.clipboard) Object.assign(clipboard, reply.clipboard);
  return lookup(project, pool, reply.result);
}
export const pruneGroups = project => { run('pruneGroups', project); };
export const setLayerGroup = (project, layerId, groupId) => object('setLayerGroup', project, layerId, groupId ?? null);
export const createGroupForLayer = (project, layerId, name) => object('createGroupForLayer', project, layerId, name ?? null);
export const ungroup = (project, groupId) => { run('ungroup', project, groupId); };
export const duplicateLayer = (project, layerId) => object('duplicateLayer', project, layerId);
export const clearLayerClips = (project, layerId) => object('clearLayerClips', project, layerId);
