// The MIT License(MIT)
//
// Copyright(c) 2022 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of
// this software and associated documentation files(the "Software"), to deal in
// the Software without restriction, including without limitation the rights to
// use, copy, modify, merge, publish, distribute, sublicense, and / or sell copies of
// the Software, and to permit persons to whom the Software is furnished to do so,
// subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
// FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR
// COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
// IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
// CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

// NVIDIA Image Scaling SDK v1.0.3, NVScaler (NIS_Scaler.h), ported by mantra
// from the compute shader to a fragment shader: each output pixel loads its
// own 6x6 luma neighbourhood and 2x2 edge map instead of a shared-memory
// tile; the filtering is NIS_Scaler.h's (SDR, no viewport, no NV12).
// Needs, before #include: sampler2D src, Texel(ivec2) (clamped texelFetch),
// and the config below (NVScalerUpdateConfig, upscalers/nis.cpp).

#include "nis_coef.glsl"

struct NisConfig {
  float kDetectRatio, kDetectThres, kMinContrastRatio, kRatioNorm;
  float kContrastBoost, kEps, kSharpStartY, kSharpScaleY;
  float kSharpStrengthMin, kSharpStrengthScale, kSharpLimitMin, kSharpLimitScale;
  float kScaleX, kScaleY;
};

#define kNisPhaseCount 64

float NisY(vec3 rgb) { return 0.2126 * rgb.x + 0.7152 * rgb.y + 0.0722 * rgb.z; }

// GetEdgeMap: the 3x3 luma around p[i + 1][j + 1].
vec4 NisEdgeMap(NisConfig k, float p[6][6], int i, int j) {
  const float g_0 = abs(p[0 + i][0 + j] + p[0 + i][1 + j] + p[0 + i][2 + j] - p[2 + i][0 + j] -
                        p[2 + i][1 + j] - p[2 + i][2 + j]);
  const float g_45 = abs(p[1 + i][0 + j] + p[0 + i][0 + j] + p[0 + i][1 + j] - p[2 + i][1 + j] -
                         p[2 + i][2 + j] - p[1 + i][2 + j]);
  const float g_90 = abs(p[0 + i][0 + j] + p[1 + i][0 + j] + p[2 + i][0 + j] - p[0 + i][2 + j] -
                         p[1 + i][2 + j] - p[2 + i][2 + j]);
  const float g_135 = abs(p[1 + i][0 + j] + p[2 + i][0 + j] + p[2 + i][1 + j] - p[0 + i][1 + j] -
                          p[0 + i][2 + j] - p[1 + i][2 + j]);

  const float g_0_90_max = max(g_0, g_90);
  const float g_0_90_min = min(g_0, g_90);
  const float g_45_135_max = max(g_45, g_135);
  const float g_45_135_min = min(g_45, g_135);

  if (g_0_90_max + g_45_135_max == 0.0) return vec4(0.0);

  const float e_0_90 = min(g_0_90_max / (g_0_90_max + g_45_135_max), 1.0);
  const float e_45_135 = 1.0 - e_0_90;

  const bool c_0_90 = (g_0_90_max > (g_0_90_min * k.kDetectRatio)) &&
                      (g_0_90_max > k.kDetectThres) && (g_0_90_max > g_45_135_min);
  const bool c_45_135 = (g_45_135_max > (g_45_135_min * k.kDetectRatio)) &&
                        (g_45_135_max > k.kDetectThres) && (g_45_135_max > g_0_90_min);
  const bool c_g_0_90 = g_0_90_max == g_0;
  const bool c_g_45_135 = g_45_135_max == g_45;

  const float f_e_0_90 = (c_0_90 && c_45_135) ? e_0_90 : 1.0;
  const float f_e_45_135 = (c_0_90 && c_45_135) ? e_45_135 : 1.0;

  const float weight_0 = (c_0_90 && c_g_0_90) ? f_e_0_90 : 0.0;
  const float weight_90 = (c_0_90 && !c_g_0_90) ? f_e_0_90 : 0.0;
  const float weight_45 = (c_45_135 && c_g_45_135) ? f_e_45_135 : 0.0;
  const float weight_135 = (c_45_135 && !c_g_45_135) ? f_e_45_135 : 0.0;
  return vec4(weight_0, weight_90, weight_45, weight_135);
}

float NisCalcLTI(NisConfig k, float p0, float p1, float p2, float p3, float p4, float p5,
                 int phase_index) {
  const bool selector = (phase_index <= kNisPhaseCount / 2);
  float sel = selector ? p0 : p3;
  const float a_min = min(min(p1, p2), sel);
  const float a_max = max(max(p1, p2), sel);
  sel = selector ? p2 : p5;
  const float b_min = min(min(p3, p4), sel);
  const float b_max = max(max(p3, p4), sel);
  const float a_cont = a_max - a_min;
  const float b_cont = b_max - b_min;
  const float cont_ratio = max(a_cont, b_cont) / (min(a_cont, b_cont) + k.kEps);
  return (1.0 - clamp((cont_ratio - k.kMinContrastRatio) * k.kRatioNorm, 0.0, 1.0)) *
         k.kContrastBoost;
}

float NisEvalPoly6(NisConfig k, float pxl[6], int phase_int) {
  float y = 0.0, y_usm = 0.0;
  for (int i = 0; i < 6; ++i) {
    y += kNisCoefScaler[phase_int * 6 + i] * pxl[i];
    y_usm += kNisCoefUsm[phase_int * 6 + i] * pxl[i];
  }
  // a piece-wise ramp based on luma
  const float y_scale = 1.0 - clamp((y - k.kSharpStartY) * k.kSharpScaleY, 0.0, 1.0);
  // sharpen as a function of luma
  const float y_sharpness = y_scale * k.kSharpStrengthScale + k.kSharpStrengthMin;
  y_usm *= y_sharpness;
  // limit USM as a function of luma
  const float y_sharpness_limit = (y_scale * k.kSharpLimitScale + k.kSharpLimitMin) * y;
  y_usm = min(y_sharpness_limit, max(-y_sharpness_limit, y_usm));
  // reduce ringing
  y_usm *= NisCalcLTI(k, pxl[0], pxl[1], pxl[2], pxl[3], pxl[4], pxl[5], phase_int);
  return y + y_usm;
}

float NisFilterNormal(float p[6][6], int phase_x_frac_int, int phase_y_frac_int) {
  float h_acc = 0.0;
  for (int j = 0; j < 6; ++j) {
    float v_acc = 0.0;
    for (int i = 0; i < 6; ++i) {
      v_acc += p[i][j] * kNisCoefScaler[phase_y_frac_int * 6 + i];
    }
    h_acc += v_acc * kNisCoefScaler[phase_x_frac_int * 6 + j];
  }
  return h_acc;
}

float NisAddDirFilters(NisConfig k, float p[6][6], float phase_x_frac, float phase_y_frac,
                       int phase_x_frac_int, int phase_y_frac_int, vec4 w) {
  float f = 0.0;
  if (w.x > 0.0) {
    // 0 deg filter
    float interp0Deg[6];
    for (int i = 0; i < 6; ++i) interp0Deg[i] = mix(p[i][2], p[i][3], phase_x_frac);
    f += NisEvalPoly6(k, interp0Deg, phase_y_frac_int) * w.x;
  }
  if (w.y > 0.0) {
    // 90 deg filter
    float interp90Deg[6];
    for (int i = 0; i < 6; ++i) interp90Deg[i] = mix(p[2][i], p[3][i], phase_y_frac);
    f += NisEvalPoly6(k, interp90Deg, phase_x_frac_int) * w.y;
  }
  if (w.z > 0.0) {
    // 45 deg filter
    float pphase_b45 = 0.5 + 0.5 * (phase_x_frac - phase_y_frac);
    float temp_interp45Deg[7];
    temp_interp45Deg[1] = mix(p[2][1], p[1][2], pphase_b45);
    temp_interp45Deg[3] = mix(p[3][2], p[2][3], pphase_b45);
    temp_interp45Deg[5] = mix(p[4][3], p[3][4], pphase_b45);
    {
      pphase_b45 = pphase_b45 - 0.5;
      const float a = (pphase_b45 >= 0.0) ? p[0][2] : p[2][0];
      const float b = (pphase_b45 >= 0.0) ? p[1][3] : p[3][1];
      const float c = (pphase_b45 >= 0.0) ? p[2][4] : p[4][2];
      const float d = (pphase_b45 >= 0.0) ? p[3][5] : p[5][3];
      temp_interp45Deg[0] = mix(p[1][1], a, abs(pphase_b45));
      temp_interp45Deg[2] = mix(p[2][2], b, abs(pphase_b45));
      temp_interp45Deg[4] = mix(p[3][3], c, abs(pphase_b45));
      temp_interp45Deg[6] = mix(p[4][4], d, abs(pphase_b45));
    }
    float interp45Deg[6];
    float pphase_p45 = phase_x_frac + phase_y_frac;
    if (pphase_p45 >= 1.0) {
      for (int i = 0; i < 6; i++) interp45Deg[i] = temp_interp45Deg[i + 1];
      pphase_p45 = pphase_p45 - 1.0;
    } else {
      for (int i = 0; i < 6; i++) interp45Deg[i] = temp_interp45Deg[i];
    }
    f += NisEvalPoly6(k, interp45Deg, int(pphase_p45 * 64.0)) * w.z;
  }
  if (w.w > 0.0) {
    // 135 deg filter
    float pphase_b135 = 0.5 * (phase_x_frac + phase_y_frac);
    float temp_interp135Deg[7];
    temp_interp135Deg[1] = mix(p[3][1], p[4][2], pphase_b135);
    temp_interp135Deg[3] = mix(p[2][2], p[3][3], pphase_b135);
    temp_interp135Deg[5] = mix(p[1][3], p[2][4], pphase_b135);
    {
      pphase_b135 = pphase_b135 - 0.5;
      const float a = (pphase_b135 >= 0.0) ? p[5][2] : p[3][0];
      const float b = (pphase_b135 >= 0.0) ? p[4][3] : p[2][1];
      const float c = (pphase_b135 >= 0.0) ? p[3][4] : p[1][2];
      const float d = (pphase_b135 >= 0.0) ? p[2][5] : p[0][3];
      temp_interp135Deg[0] = mix(p[4][1], a, abs(pphase_b135));
      temp_interp135Deg[2] = mix(p[3][2], b, abs(pphase_b135));
      temp_interp135Deg[4] = mix(p[2][3], c, abs(pphase_b135));
      temp_interp135Deg[6] = mix(p[1][4], d, abs(pphase_b135));
    }
    float interp135Deg[6];
    float pphase_p135 = 1.0 + (phase_x_frac - phase_y_frac);
    if (pphase_p135 >= 1.0) {
      for (int i = 0; i < 6; ++i) interp135Deg[i] = temp_interp135Deg[i + 1];
      pphase_p135 = pphase_p135 - 1.0;
    } else {
      for (int i = 0; i < 6; ++i) interp135Deg[i] = temp_interp135Deg[i];
    }
    f += NisEvalPoly6(k, interp135Deg, int(pphase_p135 * 64.0)) * w.w;
  }
  return f;
}

// One output pixel (dst: its integer coordinates), as NVScaler's inner loop.
vec4 NisScale(NisConfig k, ivec2 dst, vec2 src_size) {
  const vec2 src_pos = (vec2(dst) + 0.5) * vec2(k.kScaleX, k.kScaleY) - 0.5;
  const ivec2 base = ivec2(floor(src_pos));
  const vec2 frac = src_pos - floor(src_pos);
  const int fx_int = int(frac.x * float(kNisPhaseCount));
  const int fy_int = int(frac.y * float(kNisPhaseCount));

  // The 6x6 luma support, p[row][column], from 2 above / left of base.
  float p[6][6];
  for (int i = 0; i < 6; ++i) {
    for (int j = 0; j < 6; ++j) p[i][j] = NisY(Texel(base + ivec2(j - 2, i - 2)).rgb);
  }
  // The edge maps of base and its right, lower and lower-right neighbours.
  const vec4 e00 = NisEdgeMap(k, p, 1, 1), e01 = NisEdgeMap(k, p, 1, 2);
  const vec4 e10 = NisEdgeMap(k, p, 2, 1), e11 = NisEdgeMap(k, p, 2, 2);
  const vec4 w = mix(mix(e00, e01, frac.x), mix(e10, e11, frac.x), frac.y);

  const float baseWeight = 1.0 - w.x - w.y - w.z - w.w;
  float opY = NisFilterNormal(p, fx_int, fy_int) * baseWeight;
  opY += NisAddDirFilters(k, p, frac.x, frac.y, fx_int, fy_int, w);

  // Chroma: bilinear, moved to the filtered luma.
  vec4 op = textureLod(src, (src_pos + 0.5) / src_size, 0.0);
  op.rgb += opY - NisY(op.rgb);
  return vec4(clamp(op.rgb, 0.0, 1.0), op.a);
}
