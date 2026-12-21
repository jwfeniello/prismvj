// reference/persistent-clips.js on the C++ port (engine/src/logic/composition.cpp).
import { call } from './binding.mjs';
// Loads the catalog (definitions, blend modes) that createLayer/createClip read.
import './model.mjs';
import { mergeProject, lookup } from './merge.mjs';

function run(method, project, ...args) {
  const reply = call('compositionCall', method, project, ...args);
  return { result: reply.result, pool: mergeProject(project, reply.project) };
}

export function persistentAt(project, layer, column) {
  const { result, pool } = run('persistentAt', project, layer.id, column);
  return result ? { clip: lookup(project, pool, result.clipId), deckId: result.deckId } : null;
}
export function visibleSlot(project, layer, deckId, column) {
  const { result, pool } = run('visibleSlot', project, layer.id, deckId, column);
  return { clip: result.clipId ? lookup(project, pool, result.clipId) : null, covered: result.coveredId ? lookup(project, pool, result.coveredId) : null, persistentFrom: result.persistentFrom };
}
export function visibleClips(project, layer, deckId) {
  const { result, pool } = run('visibleClips', project, layer.id, deckId);
  return result.map(id => id ? lookup(project, pool, id) : null);
}
export function setPersistent(project, clipId, enabled) {
  const { result, pool } = run('setPersistent', project, clipId, enabled);
  return result ? lookup(project, pool, result) : null;
}
export function reconcilePersistent(project, preferredClip) {
  if (!preferredClip?.persistent) return;
  run('reconcilePersistent', project, preferredClip.id);
}
