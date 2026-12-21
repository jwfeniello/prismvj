// reference/output/geometry.js on the C++ port (engine/src/output/geometry.cpp).
import { call } from './binding.mjs';

export const UNIT_SQUARE = Object.freeze([{ x: 0, y: 0 }, { x: 1, y: 0 }, { x: 1, y: 1 }, { x: 0, y: 1 }]);
export const IDENTITY3 = Object.freeze([1, 0, 0, 0, 1, 0, 0, 0, 1]);

export const solveLinear = (matrix, vector) => { const x = call('solveLinear', matrix, vector); return x && Float64Array.from(x); };
export const homographyFromPoints = (src, dst) => call('homographyFromPoints', src, dst);
export const quadHomography = corners => call('quadHomography', corners);
export const applyHomography = (H, x, y) => call('applyHomography', H, x, y);
export const multiplyMat3 = (A, B) => call('multiplyMat3', A, B);
export const invertHomography = H => call('invertHomography', H);
export const warpTangents = warp => call('warpTangents', warp);
// The evaluator keeps the warp; each evaluation is one call.
export function createWarpEvaluator(warp) {
  const copy = warp ? JSON.parse(JSON.stringify(warp)) : warp;
  return (u, v) => call('evaluateWarp', copy, u, v);
}
export const evaluateWarp = (warp, u, v) => call('evaluateWarp', warp, u, v);
export const inputPoint = (input, u, v) => call('inputPoint', input, u, v);
export const rectToPolygon = (rect, rotation = 0) => call('rectToPolygon', rect, rotation);
export const polygonBounds = points => call('polygonBounds', points);
export const polygonArea = points => call('polygonArea', points);
export const pointInPolygon = (point, polygon) => call('pointInPolygon', point, polygon);
export const segmentsIntersect = (p1, p2, p3, p4) => call('segmentsIntersect', p1, p2, p3, p4);
export const isSimplePolygon = points => call('isSimplePolygon', points);
export const triangulate = points => call('triangulate', points);
export const triangleArea = (points, indices) => call('triangleArea', points, indices);
export const flattenPath = (points, mode = 'linear', segments = 16) => call('flattenPath', points, mode, segments);
export const snapValue = (value, targets, threshold) => call('snapValue', value, targets, threshold);
export const snapPoint = (point, options = {}) => call('snapPoint', point, options);
export const snapRect = (rect, options = {}) => call('snapRect', rect, options);
export const roundTo = (value, step = 1) => call('roundTo', value, step);
export const sliceSignature = slice => call('sliceSignature', slice);
export const maskSignature = mask => call('maskSignature', mask);
export function buildSliceMesh(slice, options = {}) {
  const mesh = call('buildSliceMesh', slice, options);
  const { wideIndices, ...rest } = mesh;
  return { ...rest, positions: Float32Array.from(mesh.positions), uvs: Float32Array.from(mesh.uvs), locals: Float32Array.from(mesh.locals),
    indices: (wideIndices ? Uint32Array : Uint16Array).from(mesh.indices) };
}
export const meshScreenPositions = mesh => Float32Array.from(call('meshScreenPositions', mesh));
export const sliceOutputOutline = (slice, steps = 8) => call('sliceOutputOutline', slice, steps);
export const sliceInputOutline = slice => call('sliceInputOutline', slice);
