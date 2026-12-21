// reference/track-triggers.js on the C++ port (engine/src/logic/track_triggers.cpp).
import { call } from './binding.mjs';

export const TRIGGER_LIMIT = 256;
export const normalizeTrackTriggers = value => call('normalizeTrackTriggers', value);
export const triggerMatches = (trigger, player) => call('triggerMatches', trigger, player);
// Returns the caller's own player object, as the original does.
export function playerFor(trigger, players, options = {}) {
  const chosen = call('playerFor', trigger, players || [], options);
  return chosen ? { player: players[chosen.index], live: chosen.live } : null;
}
export const clipPosition = (trigger, player, clip, elapsed = 0) => call('clipPosition', trigger, player, clip, elapsed);
export const trackLabel = trigger => call('trackLabel', trigger);
