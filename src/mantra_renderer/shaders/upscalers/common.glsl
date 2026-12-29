// Shared by the upscaler filters (upscale_pass.h, upscalers/): the
// picture to filter and the push constants (upscalers/upscale_filter.h
// UpscaleConstants).
layout(set = 0, binding = 0) uniform sampler2D src;  // linear, clamp to edge

layout(push_constant) uniform PushConstants {
  uvec4 con0, con1, con2, con3;  // the filter's own constants
  vec2 src_size;  // source image, pixels
  vec2 dst_size;  // output image, pixels
  uint mode;      // classic.frag: 1 nearest, 2 sharp bilinear, 3 bicubic
  float sharpness;
} pc;

layout(location = 0) out vec4 out_color;
