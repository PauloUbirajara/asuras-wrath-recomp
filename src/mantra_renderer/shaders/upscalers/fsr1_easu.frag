#version 450
// AMD FidelityFX FSR 1 edge-adaptive upscale, EASU (fsr1/, MIT).
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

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
