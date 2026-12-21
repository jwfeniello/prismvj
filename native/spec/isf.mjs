// parseISF of reference/fx/isf.js on the C++ port (engine/src/logic/isf_parse.cpp).
import { call } from './binding.mjs';

export { ISF_LIMITS, ISF_IMAGE_SOURCES, splitHeader } from '../../reference/fx/isf.js';
// Pass sizes are evaluated by the engine's ISF runtime (engine/src/core/isf.cpp), not the parser.
export { evaluateSize } from '../../reference/fx/isf.js';

export function parseISF(text, options = {}) {
  if (typeof text !== 'string') throw new TypeError('ISF source must be a string.');
  return call('parseISF', text, options ?? {});
}
// The AST without NaN: JSON carries numbers only.
export const parseSizeExpression = (source, variables) => call('isfSizeExpression', source, [...variables]);
export const isfKind = header => call('isfKind', header ?? null);
export const isfCatalogEntry = definition => call('isfCatalogEntry', definition);
