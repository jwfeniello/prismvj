// The WebGL compositor's own programs (sources without a catalog entry, legacy
// effects, transforms, copies, masks), shared by reference/engine.js and by
// scripts/export-catalog.mjs for the native engine. All intermediate textures
// use premultiplied alpha.
export const VERTEX = `#version 300 es
precision highp float;
out vec2 uv;
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  uv = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}`;

export const SOURCE = `#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
uniform int uSource;
uniform float uTime;
uniform vec3 uColor;
uniform vec2 uFit;
uniform float uAspect;
uniform vec3 uChannels;
uniform bool uIgnoreAlpha;
float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1,311.7))) * 43758.5453); }
void main() {
  vec2 q = (uv-0.5)/uFit+0.5;
  if (any(lessThan(q,vec2(0.0))) || any(greaterThan(q,vec2(1.0)))) { frag = vec4(0.0); return; }
  if (uSource == 0) {
    vec4 texel = texture(uImage,q);
    if (uIgnoreAlpha) texel.a = 1.0;
    frag = vec4(texel.rgb * uChannels * texel.a, texel.a);
    return;
  }
  vec2 v = (q - 0.5) * vec2(uAspect,1.0);
  float t = uTime;
  vec3 color = uColor;
  if (uSource == 1) {
    float f = sin(v.x*9.0+t) + sin(v.y*11.0-t*1.3) + sin(length(v)*16.0-t*1.8);
    color = 0.5 + 0.5*cos(f + vec3(0.0,2.1,4.2) + uColor*3.0);
  } else if (uSource == 2) {
    vec2 g = abs(fract((v + vec2(t*0.04,t*0.02))*12.0)-0.5);
    float line = 1.0-smoothstep(0.035,0.065,min(g.x,g.y));
    color = uColor * (0.07 + line*0.93);
  } else if (uSource == 3) {
    float r = length(v);
    float rings = 0.5+0.5*sin(r*70.0-t*5.0);
    color = mix(uColor*0.025,uColor,rings*rings);
  } else if (uSource == 4) {
    float n = hash(floor(q*vec2(640.0,360.0)) + floor(t*24.0));
    color = uColor*n;
  }
  frag = vec4(color*uChannels,1.0);
}`;

export const EFFECT = `#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
uniform int uEffect;
uniform float uAmount;
uniform float uTime;
uniform vec2 uResolution;
void main() {
  vec2 q = uv;
  float a = clamp(uAmount,0.0,1.0);
  if (uEffect == 7 && a > 0.001) {
    float size = 1.0 + a*a*90.0;
    vec2 cells = max(vec2(1.0),uResolution/size);
    q = (floor(q*cells)+0.5)/cells;
  }
  if (uEffect == 8 && a > 0.001) {
    q.x = abs(q.x-0.5)*2.0;
    if (a > 0.66) q.y = abs(q.y-0.5)*2.0;
  }
  if (uEffect == 9 && a > 0.001) {
    vec2 p = (q-0.5)*vec2(uResolution.x/uResolution.y,1.0);
    float sector = 6.28318530718 / (2.0 + floor(a*14.0));
    float theta = abs(mod(atan(p.y,p.x),sector)-sector*0.5);
    q = vec2(cos(theta),sin(theta))*length(p);
    q.x /= uResolution.x/uResolution.y;
    q += 0.5;
  }
  vec4 pixel = texture(uImage,q);
  vec3 rgb = pixel.a > 0.00001 ? pixel.rgb / pixel.a : vec3(0.0);
  float gray = dot(rgb,vec3(0.2126,0.7152,0.0722));
  if (uEffect == 1) rgb = mix(rgb,1.0-rgb,a);
  else if (uEffect == 2) rgb = mix(rgb,vec3(gray),a);
  else if (uEffect == 3) rgb *= a*2.0;
  else if (uEffect == 4) rgb = (rgb-0.5)*(a*2.0)+0.5;
  else if (uEffect == 5) rgb = mix(vec3(gray),rgb,a*2.0);
  else if (uEffect == 6) {
    float angle = (a-0.5)*6.28318530718;
    vec3 axis = normalize(vec3(1.0));
    rgb = rgb*cos(angle) + cross(axis,rgb)*sin(angle) + axis*dot(axis,rgb)*(1.0-cos(angle));
  }
  if (uEffect == 10 && a > 0.001 && fract(uTime*(1.0+a*24.0)) > 0.5) pixel.a = 0.0;
  frag = vec4(clamp(rgb,0.0,1.0)*pixel.a,pixel.a);
}`;

export const TRANSFORM = `#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
uniform mat3 uInverse;
uniform vec2 uResolution;
uniform bool uValid;
void main() {
  if (!uValid) { frag = vec4(0.0); return; }
  vec3 point = uInverse*vec3((uv-0.5)*uResolution,1.0);
  if (point.z <= 0.0000001) { frag = vec4(0.0); return; }
  vec2 q = point.xy/point.z/uResolution+0.5;
  if (any(lessThan(q,vec2(0.0))) || any(greaterThan(q,vec2(1.0)))) frag = vec4(0.0);
  else frag = texture(uImage,q);
}`;

export const COPY = `#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
uniform float uOpacity;
uniform bool uOpaque;
void main() {
  vec4 pixel = texture(uImage,uv)*uOpacity;
  frag = vec4(pixel.rgb,uOpaque ? 1.0 : pixel.a);
}`;

// RGB channel switches for generated sources (inputs are premultiplied).
export const CHANNELS = `#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
uniform vec3 uChannels;
void main() { vec4 c = texture(uImage, uv); frag = vec4(c.rgb * uChannels, c.a); }`;

export const MASK = `#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
uniform sampler2D uMask;
uniform bool uAlpha;
uniform bool uInvert;
uniform bool uLuma;
void main() {
  vec4 mask = texture(uMask,uv);
  float amount = uAlpha ? mask.a : uLuma ? dot(mask.rgb,vec3(0.2126,0.7152,0.0722)) : mask.r;
  if (uInvert) amount = 1.0-amount;
  frag = texture(uImage,uv)*amount;
}`;

export const LEGACY_EFFECTS = { invert: 1, grayscale: 2, brightness: 3, contrast: 4, saturation: 5, hue: 6, pixelate: 7, mirror: 8, kaleidoscope: 9, strobe: 10 };
export const LEGACY_SOURCES = { plasma: 1, grid: 2, rings: 3, noise: 4, solid: 5 };
