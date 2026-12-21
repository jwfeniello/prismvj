// reference/controllers/apc.js on the C++ port (engine/src/logic/apc.cpp).
import { call } from './binding.mjs';

const deepFreeze = value => { if (value && typeof value === 'object') { Object.values(value).forEach(deepFreeze); Object.freeze(value); } return value; };
const constants = call('apcConstants');
const object = pairs => Object.fromEntries(pairs);
export const MODELS = deepFreeze(Object.fromEntries(constants.MODELS.map(([id, model]) => [id, object(model)])));
export const { COLUMNS, ROWS, STRIPS } = constants;
export const NOTE = deepFreeze(object(constants.NOTE)), CC = deepFreeze(object(constants.CC)), LED = deepFreeze(object(constants.LED));
export const IDENTITY_REQUEST = deepFreeze(constants.IDENTITY_REQUEST);
const bytes = data => data == null ? null : Array.from(data);

export function matchModel(name) {
  const id = call('apcMatchModel', String(name || ''));
  return id ? MODELS[id] : null;
}
export const identityDeviceId = (model, data) => call('apcIdentityDeviceId', model, bytes(data));
export const introduction = (model, mode = 0x41, deviceId = 0x7f) => call('apcIntroduction', model, mode, deviceId);
export const decode = (data, model = MODELS.apc40) => call('apcDecode', bytes(data), model);
export const ledFrame = (model, view) => new Map(call('apcLedFrame', model, view));
export const ringSetup = model => call('apcRingSetup', model);
