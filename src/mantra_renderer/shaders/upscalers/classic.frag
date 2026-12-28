#version 450
// Classic filters: mode 1 nearest, 2 sharp bilinear, 3 bicubic (Catmull-Rom).
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

ivec2 Clamped(ivec2 p) { return clamp(p, ivec2(0), ivec2(pc.src_size) - 1); }
vec4 Texel(ivec2 p) { return texelFetch(src, Clamped(p), 0); }

// Catmull-Rom weights for the 4 taps around a texel fraction f.
vec4 CatmullRom(float f) {
  float f2 = f * f, f3 = f2 * f;
  return vec4(-0.5 * f3 + f2 - 0.5 * f, 1.5 * f3 - 2.5 * f2 + 1.0,
              -1.5 * f3 + 2.0 * f2 + 0.5 * f, 0.5 * f3 - 0.5 * f2);
}

void main() {
  vec2 ratio = pc.src_size / pc.dst_size;
  vec2 pos = gl_FragCoord.xy * ratio;  // source pixels
  if (pc.mode == 1u) {
    out_color = Texel(ivec2(floor(pos)));
    return;
  }
  if (pc.mode == 2u) {
    // Sharp bilinear: each source pixel kept flat over its enlarged area,
    // blended only across the one output pixel at its edge (no uneven
    // pixel sizes at non-integer scales, no blur).
    vec2 scale = max(1.0 / ratio, vec2(1.0));
    vec2 region = 0.5 - 0.5 / scale;
    vec2 d = fract(pos) - 0.5;
    vec2 f = (d - clamp(d, -region, region)) * scale + 0.5;
    out_color = textureLod(src, (floor(pos) + f) / pc.src_size, 0.0);
    return;
  }
  vec2 p = pos - 0.5;
  ivec2 base = ivec2(floor(p));
  vec2 f = p - vec2(base);
  // Bicubic (Catmull-Rom).
  vec4 wx = CatmullRom(f.x), wy = CatmullRom(f.y);
  vec4 sum = vec4(0.0);
  for (int j = 0; j < 4; ++j) {
    vec4 row = Texel(base + ivec2(-1, j - 1)) * wx.x + Texel(base + ivec2(0, j - 1)) * wx.y +
               Texel(base + ivec2(1, j - 1)) * wx.z + Texel(base + ivec2(2, j - 1)) * wx.w;
    sum += row * wy[j];
  }
  out_color = sum;
}
