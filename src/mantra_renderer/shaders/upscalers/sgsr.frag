#version 450
// Qualcomm Snapdragon Game Super Resolution 1 (sgsr/, BSD-3).
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

#include "sgsr/sgsr1.glsl"

void main() {
  out_color = SgsrUpscale(gl_FragCoord.xy / pc.dst_size, vec4(1.0 / pc.src_size, pc.src_size));
}
