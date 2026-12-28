#version 450
// FSR 1 sharpening, RCAS, after EASU (same size in and out).
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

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
