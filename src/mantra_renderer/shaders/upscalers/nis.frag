#version 450
// NVIDIA Image Scaling's NVScaler, with its sharpening (nis/, MIT).
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

ivec2 Clamped(ivec2 p) { return clamp(p, ivec2(0), ivec2(pc.src_size) - 1); }
vec4 Texel(ivec2 p) { return texelFetch(src, Clamped(p), 0); }
#include "nis/nis_scaler.glsl"

void main() {
  // NVScalerUpdateConfig's values (upscalers/nis.cpp), in con0..con3.
  vec4 c0 = uintBitsToFloat(pc.con0), c1 = uintBitsToFloat(pc.con1);
  vec4 c2 = uintBitsToFloat(pc.con2), c3 = uintBitsToFloat(pc.con3);
  NisConfig k = NisConfig(c0.x, c0.y, c0.z, c0.w, c1.x, c1.y, c1.z, c1.w, c2.x, c2.y, c2.z, c2.w,
                          c3.x, c3.y);
  out_color = NisScale(k, ivec2(gl_FragCoord.xy), pc.src_size);
}
