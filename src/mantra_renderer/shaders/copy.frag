#version 450
// mantra texel copy: resolves (render target -> resolved surface) and the
// frontbuffer present (resolved surface -> presenter guest output).
//   dst(x, y) = swizzle(scale * src(x + src_offset.x, y + src_offset.y))
// Multisampled sources average the samples selected by sample_mask.
#extension GL_EXT_samplerless_texture_functions : require

#ifdef MULTISAMPLE
layout(set = 0, binding = 0) uniform texture2DMS src_texture;
#else
layout(set = 0, binding = 0) uniform texture2D src_texture;
// mode 3: what the sides blur (the picture before its HUD, or the source).
layout(set = 0, binding = 1) uniform texture2D blur_texture;
#endif

layout(push_constant) uniform PushConstants {
  vec2 src_offset;
  uint sample_mask;
  float scale;
  // Per output component: 0-3 = source component, 4 = 0.0, 5 = 1.0.
  uvec4 swizzle;
  // 0 = plain copy, 1 = float -> 7e3 bits as 10:10:10:2 unorm (then scale and
  // swizzle),
  // 2 = 10:10:10:2 unorm holding 7e3 bits -> float.
  uint mode;
  // Source pixels per destination pixel; bilinear when linear != 0.
  float src_ratio;
  uint linear;
  // mode 3: outside band (x0, y0, x1, y1 in source pixels), the band's
  // picture blurred, darkened and enlarged to cover: sampled at
  // centre + (p - centre) * band_scale.
  // Scalars, not a vec4: laid out as the C++ struct (no 16-byte alignment).
  float band_x0, band_y0, band_x1, band_y1;
  float band_scale;
  // Source pixels per destination pixel, vertically (src_ratio: across).
  float src_ratio_y;
} pc;

// Xenos 7e3: 3-bit exponent (bias 3), 7-bit mantissa, [0, 31.875].
uvec3 Float32To7e3(vec3 f) {
  uvec3 b = floatBitsToUint(clamp(f, vec3(0.0), vec3(31.875)));
  uvec3 denorm = ((b & 0x7FFFFFu) | 0x800000u) >> min(uvec3(125u) - min(b >> 23u, uvec3(125u)), uvec3(24u));
  uvec3 norm = b + 0xC2000000u;
  uvec3 f10 = mix(norm, denorm, lessThan(b, uvec3(0x3E800000u)));
  return ((f10 + 0x7FFFu + ((f10 >> 16u) & 1u)) >> 16u) & 0x3FFu;
}
vec3 Float7e3To32(uvec3 f10) {
  uvec3 e = f10 >> 7u, m = f10 & 0x7Fu;
  vec3 normal = uintBitsToFloat(((e + 124u) << 23u) | (m << 16u));
  vec3 denormal = vec3(m) * (1.0 / 512.0);
  return mix(normal, denormal, equal(e, uvec3(0u)));
}

// A 7e3 color as the 10:10:10:2 unorm its EDRAM bits read as (then scaled
// and swizzled like any copy: a resolve of those bits).
vec4 Bits7e3(vec4 value) {
  return vec4(vec3(Float32To7e3(value.rgb)) / 1023.0, round(clamp(value.a, 0.0, 1.0) * 3.0) / 3.0);
}

layout(location = 0) out vec4 out_color;

// value's component i (0-3), or 0.0 (4) / 1.0 (5). Not a local array indexed
// at run time: Mali and Adreno compilers may put such arrays in memory.
float Pick(vec4 value, uint i) {
  return i < 4u ? value[i] : (i == 5u ? 1.0 : 0.0);
}
vec4 Swizzled(vec4 value) {
  return vec4(Pick(value, pc.swizzle.x), Pick(value, pc.swizzle.y), Pick(value, pc.swizzle.z),
              Pick(value, pc.swizzle.w));
}

#ifndef MULTISAMPLE
// One texel position of blur_texture, filtered bilinearly (kept inside [lo, hi]).
vec4 Bilinear(vec2 p, ivec2 lo, ivec2 hi) {
  p -= 0.5;
  ivec2 i0 = ivec2(floor(p));
  vec2 f = p - vec2(i0);
  ivec2 a = clamp(i0, lo, hi), b = clamp(i0 + 1, lo, hi);
  return mix(mix(texelFetch(blur_texture, a, 0), texelFetch(blur_texture, ivec2(b.x, a.y), 0), f.x),
             mix(texelFetch(blur_texture, ivec2(a.x, b.y), 0), texelFetch(blur_texture, b, 0), f.x),
             f.y);
}

// The sides of a widescreen menu or movie: its picture, blurred. Cheap: 4x4
// bilinear taps spread wide, the grid turned per pixel (interleaved gradient
// noise) so it reads as one smooth blur, without blocks.
vec4 BlurredSide(vec2 src_pos) {
  vec4 band = vec4(pc.band_x0, pc.band_y0, pc.band_x1, pc.band_y1);
  vec2 centre = (band.xy + band.zw) * 0.5;
  vec2 p = centre + (src_pos - centre) * pc.band_scale;
  ivec2 lo = ivec2(ceil(band.xy)) + 1, hi = ivec2(floor(band.zw)) - 2;
  float step = (band.w - band.y) * 0.03;  // taps over ~10% of the height
  float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
  float angle = noise * 6.2831853;
  mat2 turn = mat2(cos(angle), sin(angle), -sin(angle), cos(angle)) * step;
  vec4 sum = vec4(0.0);
  float weights = 0.0;
  for (int j = 0; j < 4; ++j) {
    for (int i = 0; i < 4; ++i) {
      vec2 o = vec2(i, j) - 1.5;
      float w = exp(-dot(o, o) / 3.0);
      sum += Bilinear(p + turn * o, lo, hi) * w;
      weights += w;
    }
  }
  return sum / weights;
}
#endif

void main() {
  // Source position (render scales may differ between the two images).
  vec2 src_pos = gl_FragCoord.xy * vec2(pc.src_ratio, pc.src_ratio_y) + pc.src_offset;
  ivec2 coord = ivec2(floor(src_pos));
#ifndef MULTISAMPLE
  // The picture's outermost columns / rows are only partly drawn (its edge
  // falls inside a pixel): blurred over too, so no dark line shows there.
  const float kEdge = 1.5;
  bool side_x = pc.band_x0 > 0.0 && (src_pos.x < pc.band_x0 + kEdge || src_pos.x >= pc.band_x1 - kEdge);
  bool side_y = pc.band_y0 > 0.0 && (src_pos.y < pc.band_y0 + kEdge || src_pos.y >= pc.band_y1 - kEdge);
  if (pc.mode == 3u && (side_x || side_y)) {
    vec4 value = BlurredSide(src_pos);
    value.rgb *= 0.8;  // a little darker: the picture stands out
    // What the game drew out there (a menu band widened to the window's
    // width, a gauge at the edge) stays on top; the black it left is filled.
    // (sample_mask 0: drawn under the HUD, where what's out there is the
    // last frame's sides: blurred over.)
    if (pc.sample_mask != 0u) {
      vec4 drawn = texelFetch(src_texture, coord, 0);
      value = mix(value, drawn, smoothstep(0.0, 0.04, max(drawn.r, max(drawn.g, drawn.b))));
    }
    out_color = Swizzled(value * pc.scale);
    return;
  }
#endif
#ifndef MULTISAMPLE
  if (pc.linear != 0u) {
    ivec2 last = textureSize(src_texture, 0) - 1;
    vec2 p = src_pos - 0.5;
    ivec2 i0 = ivec2(floor(p));
    vec2 f = p - vec2(i0);
    ivec2 a = clamp(i0, ivec2(0), last), b = clamp(i0 + 1, ivec2(0), last);
    vec4 t00 = texelFetch(src_texture, a, 0), t10 = texelFetch(src_texture, ivec2(b.x, a.y), 0);
    vec4 t01 = texelFetch(src_texture, ivec2(a.x, b.y), 0), t11 = texelFetch(src_texture, b, 0);
    vec4 value = mix(mix(t00, t10, f.x), mix(t01, t11, f.x), f.y);
    if (pc.mode == 1u) value = Bits7e3(value);
    out_color = Swizzled(value * pc.scale);
    return;
  }
#endif
#ifdef MULTISAMPLE
  vec4 sum = vec4(0.0);
  float count = 0.0;
  for (int i = 0; i < 4; ++i) {
    if (((pc.sample_mask >> uint(i)) & 1u) != 0u) {
      sum += texelFetch(src_texture, coord, i);
      count += 1.0;
    }
  }
  vec4 value = sum / max(count, 1.0);
#else
  vec4 value = texelFetch(src_texture, coord, 0);
#endif
  if (pc.mode == 1u) value = Bits7e3(value);
  if (pc.mode == 2u) {
    out_color = vec4(Float7e3To32(uvec3(round(clamp(value.rgb, 0.0, 1.0) * 1023.0))), value.a);
    return;
  }
  out_color = Swizzled(value * pc.scale);
}
