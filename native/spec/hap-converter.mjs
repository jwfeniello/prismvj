// The pure parts of reference/node/hap-converter.cjs on the C++ port (engine/src/logic/hap_convert.cpp).
import { call } from './binding.mjs';

export const normalizeSettings = (value = {}) => call('hapNormalizeSettings', value);
export const resolveFormat = (format, alpha) => call('hapResolveFormat', format, alpha);
export const filterChain = ({ width, height }, settings, alpha) => call('hapFilterChain', width, height, settings, !!alpha);
export const outputSize = ({ width, height }, settings) => call('hapOutputSize', width, height, settings);
// encodeArgs(item, settings, format, destination) for file sources.
export const encodeArgs = (item, settings, format, destination) => call('hapEncodeArgs', item.source.path, item.width, item.height, !!item.hasAudio, settings, format, destination);
export const probeItem = probe => call('hapProbeItem', probe);
export const parseRate = value => call('hapParseRate', String(value ?? ''));
export const progressSeconds = line => call('hapProgress', line);
