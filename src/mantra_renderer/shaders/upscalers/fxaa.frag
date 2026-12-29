#version 450
// Edge anti-aliasing on the presented frame (same size in and out;
// written for mantra after the FXAA idea: find luma edges, walk along
// them, blend across).
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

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
