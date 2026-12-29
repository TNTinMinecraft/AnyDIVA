$input v_texcoord0, v_color0

#include <bgfx_shader.sh>

SAMPLER2D(s_texColor, 0);

// 原版 sprite_pct_font_ps 的偏移量为字库纹素，不能随屏幕分辨率改变。
// 图集只保留字形覆盖率，原 BC3 的 alpha 已放入 R8 的红色通道。
#define GLYPH(dx, dy) texture2DLodOffset(s_texColor, v_texcoord0, 0.0, ivec2(dx, dy)).r

void main()
{
    float center = texture2DLod(s_texColor, v_texcoord0, 0.0).r;
    float adjacent = max(max(GLYPH(-1,0), GLYPH(1,0)), max(GLYPH(0,-1), GLYPH(0,1)));
    float outer = max(max(GLYPH(-2,0), GLYPH(2,0)), max(GLYPH(0,-2), GLYPH(0,2)));
    float corner = max(max(GLYPH(-1,-1), GLYPH(1,-1)), max(GLYPH(-1,1), GLYPH(1,1)));
    float coverage = max(max(center, 0.90 * adjacent), max(0.60 * outer, 0.80 * corner));
    // 还原直通 alpha 的明亮字心与暗边，空白纹素避免除以零。
    gl_FragColor = vec4(v_color0.rgb * (center * v_color0.a / max(coverage, 0.000001)),
                        coverage * v_color0.a);
}
