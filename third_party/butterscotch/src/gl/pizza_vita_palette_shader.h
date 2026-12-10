#ifndef BS_PIZZA_VITA_PALETTE_SHADER_H
#define BS_PIZZA_VITA_PALETTE_SHADER_H

/* Native GLES2 replacement for shd_pal_swapper. The two palette assets have
 * six and sixteen rows. Keep the original RGBA threshold and pattern behavior;
 * a fixed loop bound avoids the original uniform-bounded floating-point loop.
 * Uniforms belong to the fragment stage, except gm_Matrices in the shared
 * alpha-fix vertex shader. Requires lossless palette/source color data. */
static const char* pizzaVitaPaletteFragmentShader =
    "#version 100\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "varying vec2 v_vTexcoord;\n"
    "varying vec4 v_vColour;\n"
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform bool gm_AlphaTestEnabled;\n"
    "uniform float gm_AlphaRefValue;\n"
    "uniform sampler2D palette_texture;\n"
    "uniform vec2 texel_size;\n"
    "uniform vec4 palette_UVs;\n"
    "uniform float palette_index;\n"
    "uniform sampler2D pattern_texture;\n"
    "uniform int pattern_enabled;\n"
    "uniform int pattern_solid_color;\n"
    "uniform float color_array[2];\n"
    "uniform vec4 pattern_tex_data;\n"
    "uniform vec4 pattern_UVs;\n"
    "uniform vec4 sprite_UVs;\n"
    "uniform vec4 sprite_tex_data;\n"
    "uniform vec2 sprite_scale;\n"
    "void main() {\n"
    "  vec4 source = texture2D(gm_BaseTexture, v_vTexcoord);\n"
    "  if (gm_AlphaTestEnabled && source.a <= gm_AlphaRefValue) discard;\n"
    "  for (int row = 0; row < 16; ++row) {\n"
    "    float i = palette_UVs.y + float(row) * texel_size.y;\n"
    "    if (texel_size.y <= 0.0 || i >= palette_UVs.w) break;\n"
    "    if (distance(source, texture2D(palette_texture, vec2(palette_UVs.x, i))) <= 0.004) {\n"
    "      source = texture2D(palette_texture, vec2(palette_UVs.x + texel_size.x * palette_index, i));\n"
    "      float color_row = floor((i - palette_UVs.y) * (1.0 / texel_size.y));\n"
    "      if (pattern_enabled == 1 && (color_array[0] == color_row || color_array[1] == color_row)) {\n"
    "        vec2 pos = (v_vTexcoord - sprite_UVs.xy) * sprite_tex_data.zw;\n"
    "        vec2 edge = (pattern_UVs.zw - pattern_UVs.xy) * pattern_tex_data.zw;\n"
    "        pos = mod(pos + sprite_tex_data.xy, edge + pattern_tex_data.xy);\n"
    "        pos = pos / pattern_tex_data.zw;\n"
    "        vec2 texcoord;\n"
    "        texcoord.x = sprite_scale.x >= 0.0 ? pattern_UVs.x + pos.x : pattern_UVs.z - pos.x;\n"
    "        texcoord.y = sprite_scale.y >= 0.0 ? pattern_UVs.y + pos.y : pattern_UVs.w - pos.y;\n"
    "        if (pattern_solid_color == 1) texcoord = pattern_UVs.xy;\n"
    "        vec4 pat = texture2D(pattern_texture, texcoord);\n"
    "        source = vec4(mix(pat.rgb, source.rgb, source.a), pat.a);\n"
    "      }\n"
    "      break;\n"
    "    }\n"
    "  }\n"
    "  gl_FragColor = source * v_vColour;\n"
    "}\n";

#endif
