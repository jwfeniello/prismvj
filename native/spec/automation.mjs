// reference/automation.js on the C++ port (engine/src/logic/animation.cpp). Spectra
// come from the caller's callback: the port first lists the ones it needs.
import { call } from './binding.mjs';
import { animationId } from './animation.mjs';
import { mergeProject } from './merge.mjs';

function* animationObjects(project, frames) {
  const ownerAnimations = function* (owner) {
    if (owner?.animations) yield* Object.values(owner.animations);
    for (const effect of [...(owner?.effects || []), ...(owner?.audioEffects || [])]) if (effect?.animations) yield* Object.values(effect.animations);
  };
  yield* ownerAnimations(project);
  for (const group of project.groups || []) yield* ownerAnimations(group);
  for (const layer of project.layers || []) yield* ownerAnimations(layer);
  for (const frame of frames) yield* ownerAnimations(frame.clip);
}

export function applyAnimations(project, frames, animator, { dt = 0, beat = 0, spectrum = () => null } = {}) {
  const view = frames.map(frame => ({ clipId: frame.clip?.id, layerId: frame.layer?.id, position: frame.position, transitionIncoming: frame.transitionIncoming }));
  const spectra = {};
  for (const [source, id] of call('animationSpectrumRequests', project, view)) {
    const owner = id || (['clip', 'layer', 'group'].includes(source) ? undefined : null);
    const values = spectrum(source, owner);
    if (values?.length) spectra[`${source}|${id}`] = Array.from(values);
  }
  // Each animation object carries its state id for the duration of the call.
  const tagged = [];
  for (const animation of animationObjects(project, frames)) if (animation && typeof animation === 'object') { animation.$animation = animationId(animation); tagged.push(animation); }
  let reply;
  try { reply = call('applyAnimations', project, view, animator._id, { dt, beat }, spectra); }
  finally { for (const animation of tagged) delete animation.$animation; }
  const strip = value => { if (value && typeof value === 'object') { if (!Array.isArray(value)) delete value.$animation; for (const item of Object.values(value)) strip(item); } };
  strip(reply.project);
  mergeProject(project, reply.project);
  return reply.count;
}
