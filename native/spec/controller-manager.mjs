// reference/controllers/manager.js on the C++ port (engine/src/logic/apc_manager.cpp).
// Each call sends a snapshot of what the manager reads from the app; the
// actions and MIDI messages it returns run here, in order, through the
// caller's callbacks and Web MIDI ports. A port that refuses a message (no
// SysEx permission, unplugged) is reported back so the manager can undo what
// the send would have changed, as manager.js does when send throws.
import { call } from './binding.mjs';
import { MODELS } from './apc.mjs';

const released = new FinalizationRegistry(id => { try { call('apcManager', id, 'release'); } catch {} });
const uids = new WeakMap();
let nextUid = 0;
const uidOf = port => { if (!uids.has(port)) uids.set(port, ++nextUid); return uids.get(port); };

export class ControllerManager {
  // ctx: { getProject, clipsOf(layer), layerState(layerId), selection() -> { layerId, clipId },
  //   findClip(clipId), recording(), isEnabled(modelId), actions: {...}, onDevicesChange() }
  constructor(ctx) {
    this.ctx = ctx;
    this.devices = new Map();
    this.access = null;
    this.onState = () => this.scan();
    this.ports = new Map();
    this.id = call('apcManager', 0, 'create');
    released.register(this, this.id);
  }

  attach(access) {
    if (!access || this.access === access) return;
    this.access?.removeEventListener?.('statechange', this.onState);
    this.access = access;
    access.addEventListener?.('statechange', this.onState);
    this.scan();
  }

  snapshot() {
    const ctx = this.ctx, project = ctx.getProject(), selection = ctx.selection() || {};
    const dashboard = owner => Array.isArray(owner?.dashboard) ? owner.dashboard.map(dial => ({ value: dial?.value })) : undefined;
    const clips = {}, states = {};
    for (const layer of project.layers) {
      clips[layer.id] = Array.from(ctx.clipsOf(layer) || [], clip => clip ? { id: clip.id } : null);
      const state = ctx.layerState(layer.id);
      states[layer.id] = state ? { clipId: state.clipId, pendingClipId: state.pendingClipId } : null;
    }
    const found = ctx.findClip?.(selection.clipId);
    return {
      project: {
        layers: project.layers.map(layer => layer && { id: layer.id, bypass: layer.bypass, solo: layer.solo, group: layer.group, dashboard: dashboard(layer) }),
        columns: project.columns, decks: (project.decks || []).map(deck => ({ id: deck.id })), selectedDeckId: project.selectedDeckId,
        paused: project.paused, blackout: project.blackout, dashboard: dashboard(project),
      },
      clips, states, selection: { layerId: selection.layerId, clipId: selection.clipId }, found: found ? { dashboard: dashboard(found) } : null,
      recording: !!ctx.recording(), enabled: { apc40: !!ctx.isEnabled('apc40'), apc20: !!ctx.isEnabled('apc20') }, now: String(performance.now()),
    };
  }

  run(method, args = []) {
    let reply = call('apcManager', this.id, method, args, this.snapshot());
    const refused = [];
    for (const [output, message, effect] of reply.sends) {
      const port = this.ports.get(output);
      let ok;
      try { port?.send(message); ok = !!port; } catch { ok = false; }
      if (!ok && reply.effects[effect].kind !== 0) refused.push(reply.effects[effect]);
    }
    const { actions, changed, result } = reply;
    if (refused.length) reply = call('apcManager', this.id, 'undo', [refused], this.snapshot());
    this.adopt(reply.devices);
    for (const [name, ...rest] of actions) this.ctx.actions[name](...rest);
    for (let i = 0; i < changed; i++) this.ctx.onDevicesChange?.();
    return result;
  }

  // Keeps one object per controller, so callers can hold on to a device.
  adopt(list) {
    const next = new Map();
    for (const { inputUid, outputUid, model, ...state } of list) {
      const device = this.devices.get(state.key) || {};
      next.set(state.key, Object.assign(device, state, { model: MODELS[model], input: this.ports.get(inputUid) || null, output: this.ports.get(outputUid) || null }));
    }
    this.devices = next;
  }

  scan() {
    if (!this.access) return;
    const live = port => port && port.state !== 'disconnected';
    const describe = port => {
      const uid = uidOf(port);
      this.ports.set(uid, port);
      return { uid, ...(typeof port.name === 'string' ? { name: port.name } : {}), id: String(port.id ?? '') };
    };
    const inputs = [...this.access.inputs.values()].filter(live).map(describe), outputs = [...this.access.outputs.values()].filter(live).map(describe);
    this.run('scan', [inputs, outputs]);
  }

  setEnabled(modelId, enabled) { this.run('setEnabled', [modelId, !!enabled]); }
  handle(data, inputName) { return this.run('handle', [data == null ? [] : Array.from(data), inputName]); }
  scroll(device, rows, columns) { this.run('scroll', [device.key, rows, columns]); }
  view(device) { return this.run('view', [device.key]); }
  sync() { this.run('sync'); }
  blank(device) { this.run('blank', [device ? device.key : null]); }
  window(device) { return this.run('window', [device.key]); }
  status() { return this.run('status'); }
}
