// reference/controls.js on the C++ port (engine/src/logic/controls.cpp). The port
// changes the project and lists what to do through the context (trigger,
// select, stop, release, seek); those run here, in order, with the caller's
// callbacks and transport.
import { call } from './binding.mjs';
import { mergeProject, lookup } from './merge.mjs';
import './model.mjs';

const CALLBACKS = ['triggerClip', 'triggerColumn', 'selectLayer', 'selectClip', 'stopLayer', 'releaseClip'];

export function applyOSC(context, message) {
  if (!context?.project || !message || typeof message !== 'object') return false;
  const { project, transport } = context;
  const address = message.address ?? message.path;
  // Playhead addresses need the voices playing the clip (transport.getState).
  const states = {};
  if (transport && typeof address === 'string' && /\/clip[1-9]\d*\/(audio|video)\/position\//.test(address))
    for (const layer of project.layers) if (layer.activeClipId) { const { clip, ...state } = transport.getState(layer.id) || {}; states[layer.id] = state; }
  const callbacks = Object.fromEntries(CALLBACKS.map(name => [name, typeof context[name] === 'function']));
  const reply = call('applyOSC', project, message, { transport: !!transport, callbacks, states });
  const pool = mergeProject(project, reply.project);
  const layer = id => project.layers.find(item => item.id === id) || lookup(project, pool, id);
  for (const [kind, ...args] of reply.actions) {
    if (kind === 'triggerColumn') context.triggerColumn(args[0]);
    else if (kind === 'triggerClip') context.triggerClip(layer(args[0]), lookup(project, pool, args[1]));
    else if (kind === 'selectLayer') context.selectLayer(args[0]);
    else if (kind === 'selectClip') context.selectClip(args[0]);
    else if (kind === 'stopLayer') (context.stopLayer || (id => transport.stop(id)))(args[0]);
    else if (kind === 'releaseClip') { if (context.releaseClip) context.releaseClip(layer(args[0]), lookup(project, pool, args[1])); else transport.release(args[0], args[1]); }
    else if (kind === 'seek') transport.seek(args[0], args[1]);
  }
  return reply.handled;
}
