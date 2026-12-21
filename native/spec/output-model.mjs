// reference/output/output-model.js on the C++ port (engine/src/output/output_model.cpp).
import { call } from './binding.mjs';

const constants = call('outputConstants');
export const OUTPUT_LIMITS = Object.freeze(constants.OUTPUT_LIMITS);
export const WARP_MODES = constants.WARP_MODES;
export const BLEND_MODES = constants.BLEND_MODES;
export const POINT_MODES = constants.POINT_MODES;
export const SOURCE_PATTERN = /^(composition|(layer|group|screen):[a-zA-Z0-9_-]{1,100})$/;

export const uid = prefix => call('uid', prefix);
export const rectCorners = rect => call('rectCorners', rect);
export const boundsOf = points => call('boundsOf', points);
export const identityWarpPoints = (cols, rows) => call('identityWarpPoints', cols, rows);
export const normalizeWarp = raw => call('normalizeWarp', raw);
export const normalizeOutputConfig = (input, options = {}) => call('normalizeOutputConfig', input, options);
export const createSlice = (options = {}, ctx = {}) => call('createSlice', options, ctx);
export const createPolygonSlice = (options = {}, ctx = {}) => call('createPolygonSlice', options, ctx);
export const shapePoints = (shape = 'rect', bounds = {}) => call('shapePoints', shape, bounds);
export const createMask = (options = {}, ctx = {}) => call('createMask', options, ctx);
export const createScreen = (options = {}, ctx = {}) => call('createScreen', options, ctx);
export const screenFromComposition = (width = 1920, height = 1080) => call('screenFromComposition', width, height);
export const createOutputConfig = (ctx = {}) => call('createOutputConfig', ctx);
export const duplicateSlice = (slice, ctx = {}) => call('duplicateSlice', slice, ctx);
