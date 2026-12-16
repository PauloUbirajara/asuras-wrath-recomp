#version 450
// mantra upscaler (upscale_pass.h): a picture rendered below the game's
// resolution, enlarged to it before a full-resolution draw samples it.
// Built once per filter family:
//   (none)  mode 1 nearest, 2 sharp bilinear, 3 bicubic (Catmull-Rom),
//           4 Lanczos (3 lobes)
//   EASU    AMD FidelityFX FSR 1 edge-adaptive upscale (fsr1/, MIT)
//   SGSR    Qualcomm Snapdragon Game Super Resolution 1 (sgsr/, BSD-3)
//   RCAS    FSR 1 sharpening, after EASU (same size in and out)
//   FXAA    edge anti-aliasing on the picture before it's enlarged (same
//           size in and out; written for mantra after the FXAA idea:
//           find luma edges, walk along them, blend across)
#extension GL_GOOGLE_include_directive : require

layout(set = 0, binding = 0) uniform sampler2D src;  // linear, clamp to edge

layout(push_constant) uniform PushConstants {
  uvec4 con0, con1, con2, con3;  // EASU / RCAS constants
  vec2 src_size;  // source image, pixels
  vec2 dst_size;  // output image, pixels
  uint mode;
  float sharpness;
} pc;

layout(location = 0) out vec4 out_color;

#if defined(EASU)

#define A_GPU 1
#define A_GLSL 1
#include "fsr1/ffx_a.h"
#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return textureGather(src, p, 0); }
AF4 FsrEasuGF(AF2 p) { return textureGather(src, p, 1); }
AF4 FsrEasuBF(AF2 p) { return textureGather(src, p, 2); }
#include "fsr1/ffx_fsr1.h"

void main() {
  AF3 c;
  FsrEasuF(c, AU2(gl_FragCoord.xy), pc.con0, pc.con1, pc.con2, pc.con3);
  // EASU filters color only: alpha bilinearly.
  out_color = vec4(c, textureLod(src, gl_FragCoord.xy / pc.dst_size, 0.0).a);
}

#elif defined(RCAS)

#define A_GPU 1
#define A_GLSL 1
#include "fsr1/ffx_a.h"
#define FSR_RCAS_F 1
#define FSR_RCAS_PASSTHROUGH_ALPHA 1
AF4 FsrRcasLoadF(ASU2 p) { return texelFetch(src, p, 0); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
#include "fsr1/ffx_fsr1.h"

void main() {
  AF4 c;
  FsrRcasF(c.r, c.g, c.b, c.a, AU2(gl_FragCoord.xy), pc.con0);
  out_color = c;
}

#elif defined(FXAA)

float Luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
float LumaAt(vec2 uv) { return Luma(textureLod(src, uv, 0.0).rgb); }

void main() {
  vec2 texel = 1.0 / pc.src_size;
  vec2 uv = gl_FragCoord.xy * texel;
  vec4 center = textureLod(src, uv, 0.0);
  float m = Luma(center.rgb);
  float n = LumaAt(uv + vec2(0.0, -texel.y)), s = LumaAt(uv + vec2(0.0, texel.y));
  float w = LumaAt(uv + vec2(-texel.x, 0.0)), e = LumaAt(uv + vec2(texel.x, 0.0));
  float lo = min(m, min(min(n, s), min(w, e))), hi = max(m, max(max(n, s), max(w, e)));
  float range = hi - lo;
  if (range < max(0.0312, hi * 0.125)) {  // no edge here
    out_color = center;
    return;
  }
  float nw = LumaAt(uv - texel), se = LumaAt(uv + texel);
  float ne = LumaAt(uv + vec2(texel.x, -texel.y)), sw = LumaAt(uv + vec2(-texel.x, texel.y));

  // Horizontal or vertical edge: where luma changes most across rows / columns.
  float across_rows = abs(nw + ne - 2.0 * n) + 2.0 * abs(w + e - 2.0 * m) + abs(sw + se - 2.0 * s);
  float across_cols = abs(nw + sw - 2.0 * w) + 2.0 * abs(n + s - 2.0 * m) + abs(ne + se - 2.0 * e);
  bool horizontal = across_rows >= across_cols;
  // The neighbour on the other side of the edge: above/below or left/right.
  float l1 = horizontal ? n : w, l2 = horizontal ? s : e;
  float g1 = abs(l1 - m), g2 = abs(l2 - m);
  float step_len = horizontal ? texel.y : texel.x;
  float side_luma;
  if (g1 >= g2) {
    step_len = -step_len;
    side_luma = l1;
  } else {
    side_luma = l2;
  }
  float gradient = 0.25 * max(g1, g2);
  float edge_luma = 0.5 * (m + side_luma);
  // Half a pixel towards the edge, then walk both ways along it.
  vec2 edge_uv = uv + (horizontal ? vec2(0.0, 0.5 * step_len) : vec2(0.5 * step_len, 0.0));
  vec2 along = horizontal ? vec2(texel.x, 0.0) : vec2(0.0, texel.y);
  const float kSteps[10] = float[](1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 4.0, 8.0, 8.0);
  vec2 p1 = edge_uv - along, p2 = edge_uv + along;
  float d1 = LumaAt(p1) - edge_luma, d2 = LumaAt(p2) - edge_luma;
  bool done1 = abs(d1) >= gradient, done2 = abs(d2) >= gradient;
  for (int i = 0; i < 10 && !(done1 && done2); ++i) {
    if (!done1) {
      p1 -= along * kSteps[i];
      d1 = LumaAt(p1) - edge_luma;
      done1 = abs(d1) >= gradient;
    }
    if (!done2) {
      p2 += along * kSteps[i];
      d2 = LumaAt(p2) - edge_luma;
      done2 = abs(d2) >= gradient;
    }
  }
  float dist1 = horizontal ? uv.x - p1.x : uv.y - p1.y;
  float dist2 = horizontal ? p2.x - uv.x : p2.y - uv.y;
  bool nearer1 = dist1 < dist2;
  float nearest = min(dist1, dist2);
  // Blend only where the end found bends the right way (else the step is
  // the far side's).
  bool m_below = m - edge_luma < 0.0;
  bool good = ((nearer1 ? d1 : d2) < 0.0) != m_below;
  float offset = good ? 0.5 - nearest / (dist1 + dist2) : 0.0;
  // Subpixel aliasing (thin lines, single pixels): from the 3x3 average.
  float average = (2.0 * (n + s + w + e) + nw + ne + sw + se) / 12.0;
  float sub = clamp(abs(average - m) / range, 0.0, 1.0);
  sub = smoothstep(0.0, 1.0, sub);
  offset = max(offset, sub * sub * 0.75);
  vec2 final_uv = uv + (horizontal ? vec2(0.0, offset * step_len) : vec2(offset * step_len, 0.0));
  out_color = vec4(textureLod(src, final_uv, 0.0).rgb, center.a);
}

#elif defined(SGSR)

#include "sgsr/sgsr1.glsl"

void main() {
  out_color = SgsrUpscale(gl_FragCoord.xy / pc.dst_size, vec4(1.0 / pc.src_size, pc.src_size));
}

#else

ivec2 Clamped(ivec2 p) { return clamp(p, ivec2(0), ivec2(pc.src_size) - 1); }
vec4 Texel(ivec2 p) { return texelFetch(src, Clamped(p), 0); }

// Catmull-Rom weights for the 4 taps around a texel fraction f.
vec4 CatmullRom(float f) {
  float f2 = f * f, f3 = f2 * f;
  return vec4(-0.5 * f3 + f2 - 0.5 * f, 1.5 * f3 - 2.5 * f2 + 1.0,
              -1.5 * f3 + 2.0 * f2 + 0.5 * f, 0.5 * f3 - 0.5 * f2);
}

float Lanczos3(float x) {
  x = abs(x);
  if (x < 1e-4) return 1.0;
  if (x >= 3.0) return 0.0;
  float px = 3.14159265 * x;
  return 3.0 * sin(px) * sin(px / 3.0) / (px * px);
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
  if (pc.mode == 3u) {
    vec4 wx = CatmullRom(f.x), wy = CatmullRom(f.y);
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 4; ++j) {
      vec4 row = Texel(base + ivec2(-1, j - 1)) * wx.x + Texel(base + ivec2(0, j - 1)) * wx.y +
                 Texel(base + ivec2(1, j - 1)) * wx.z + Texel(base + ivec2(2, j - 1)) * wx.w;
      sum += row * wy[j];
    }
    out_color = sum;
    return;
  }
  // Lanczos 3, the result kept within the 4 nearest texels (no ringing halos).
  vec4 sum = vec4(0.0);
  float weights = 0.0;
  for (int j = -2; j <= 3; ++j) {
    float wy = Lanczos3(float(j) - f.y);
    for (int i = -2; i <= 3; ++i) {
      float w = Lanczos3(float(i) - f.x) * wy;
      sum += Texel(base + ivec2(i, j)) * w;
      weights += w;
    }
  }
  vec4 a = Texel(base), b = Texel(base + ivec2(1, 0));
  vec4 c = Texel(base + ivec2(0, 1)), d = Texel(base + ivec2(1, 1));
  out_color = clamp(sum / weights, min(min(a, b), min(c, d)), max(max(a, b), max(c, d)));
}

#endif
