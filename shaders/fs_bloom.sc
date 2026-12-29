$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
SAMPLER2D(s_glow, 1);
SAMPLER2D(s_medium, 2);
SAMPLER2D(s_wide, 3);
uniform vec4 u_filter;
uniform vec4 u_bloom;

// 对应 reduce_tex_reduce_composite_4。宽层四次双线性采样的偏移
// 直接来自合成常量，与最终输出分辨率无关。
vec3 wideLayer(vec2 uv)
{
    vec2 d = u_filter.xy;
    vec2 e = vec2(d.x, -d.y);
    return 0.25 * (texture2D(s_wide, uv+d).rgb + texture2D(s_wide, uv-d).rgb
                 + texture2D(s_wide, uv+e).rgb + texture2D(s_wide, uv-e).rgb);
}

// 三组高斯各经横、纵两次滤波，强度作用两次。锥形滤波仅一次，增益为强度的一半。
void main()
{
    vec2 uv = v_texcoord0;
    vec3 sum = texture2D(s_glow, uv).rgb + texture2D(s_medium, uv).rgb + wideLayer(uv);
    vec4 cone = texture2D(s_source, uv);
    gl_FragColor = vec4(0.25 * sum * u_bloom.rgb * u_bloom.rgb
                        + 0.075 * cone.rgb * u_bloom.rgb, cone.a);
}
