$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
SAMPLER2D(s_glow, 1);
SAMPLER2D(s_meter, 2);
SAMPLER2D(s_lut, 3);
SAMPLER2D(s_backdrop, 6);
#include "video.sh"
// 7～9 为背景视频保留。共享已有镜头贴图与遮挡采样，不增加渲染目标。
SAMPLER2D(s_halo, 10);
SAMPLER2D(s_streak, 11);
SAMPLER2D(s_visible, 12);
uniform vec4 u_sunCenter;
uniform vec4 u_sunRadius;
uniform vec4 u_flare;
// x 启用背景，y 背景垂直翻转，z 为 YCC 查表步长，w 在精灵纹理与视频之间选择。
uniform vec4 u_toneOptions;
uniform vec4 u_curve;   // 已合成的手动曝光、自动测光开关、色调映射类型、伽马
uniform vec4 u_gain;
uniform vec4 u_bias;
uniform vec4 u_fade;

// 在以太阳投影为原点的坐标系中采样原始光晕与射线贴图。
// 对应 tonemap_ycc_exponent_vs 的第二组纹理坐标，缩放已含屏幕宽高比。
vec2 flareUv(vec2 offset, float angle, float zoom)
{
    vec2 axis = vec2(cos(angle),sin(angle));
    return vec2(offset.x*axis.x-offset.y*axis.y,dot(offset,axis.yx))*zoom+0.5;
}

// 对应 tonemap_ycc_exponent_ps 的 t4、t5。光学叠加位于辉光、自动测光之后，
// 若将这两层提前写入 HDR，亮场会重新抬升测光值，使整幅画面变暗。
vec3 lensOverlay(vec2 uv)
{
    if (u_sunCenter.z <= 0.0) return vec3_splat(0.0);
    vec2 offset = (2.0*uv-1.0)*vec2(1.0,u_sunCenter.w)-u_sunCenter.xy;
    offset.y *= u_sunRadius.z;
    float u = u_sunCenter.x*0.5+0.5;
    vec2 visible = texture2DLod(s_visible,vec2_splat(0.5),0.0).rg;
    vec3 halo = texture2DLod(s_halo,flareUv(offset,0.43633231*u,0.375),0.0).rgb;
    vec3 ray = texture2DLod(s_streak,flareUv(offset,1.04719755*u,u_sunRadius.w),0.0).rgb;
    return halo*halo*u_flare.x*visible.x+ray*ray*u_flare.y*visible.y;
}

// 在 HDR 中合成辉光与视频，再执行原始 YCC 或 RGB 曲线及淡入淡出。
void main()
{
    vec2 uv = v_texcoord0;
    vec4 c = texture2D(s_source,uv);
    // YCC 直接使用 HDR 的 RGB。覆盖度只用于背景混合，除以 alpha 会放大半透明边缘。
    vec3 rgb = c.rgb;
    // 原版 t1 是四层已合成的低分辨率辉光，关闭时绑定黑图。
    rgb += texture2D(s_glow,uv).rgb;
    rgb += lensOverlay(uv);
    float meter = texture2D(s_meter,vec2(0.5,0.5)).x;
    float exposure = u_curve.x;
    if (u_curve.y > 0.5)
        exposure *= 0.5*(2.9*exp2(-1.8*meter)+0.4);
    vec3 backColor=vec3_splat(0.0);
    if(u_toneOptions.x>0.5)
    {
        vec2 backUv=vec2(uv.x,mix(uv.y,1.0-uv.y,u_toneOptions.y));
        backColor=0.96*(u_toneOptions.w>0.5 ? texture2D(s_backdrop,backUv).rgb : readVideo(backUv));
        if(u_curve.z<0.5)
        {
            float yv=dot(backColor,vec3(0.30,0.59,0.11));
            float radiance=-log(max(0.0001,1.0-pow(yv,1.0/(1.5*u_curve.w))))/max(exposure,0.001);
            float scale=1.0-pow(max(2.0*yv-1.0,0.0),16.0);
            rgb+=radiance*(1.0+(backColor-yv)/max(0.0001,yv*scale))*(1.0-saturate(c.a));
        }
    }
    float y = dot(rgb,vec3(0.30,0.59,0.11));
    if (u_curve.z < 0.5)
    {
        // tonemap_ycc_exponent_vs 的 o3.y = E * cb1[0].y，o3.x = E 单独用于色度。
        vec2 tone = texture2D(s_lut,vec2(y*exposure*u_toneOptions.z,0.5)).rg;
        vec2 chroma = (rgb.rb-y)*(tone.y*exposure);
        rgb = tone.x + vec3(chroma.x,dot(chroma,vec2(-0.508475,-0.186441)),chroma.y);
    }
    else
    {
        rgb = mix(vec3_splat(y),rgb,u_gain.w)*exposure;
        if (u_curve.z > 1.5) rgb = min(rgb*0.25,vec3_splat(0.80));
        else rgb = min(rgb*0.48,vec3_splat(0.96));
        rgb+=backColor*(1.0-saturate(c.a));
        rgb = pow(saturate(rgb),vec3_splat(1.0/u_curve.w));
    }
    // 原始 PS 先限制校色结果，再对模式 0 / 1 / 2 分别执行混合、乘色或加色。
    rgb = saturate(rgb*u_gain.rgb + u_bias.rgb);
    if (u_fade.a > 0.0)
    {
        if (u_bias.w < 0.5) rgb = mix(rgb,u_fade.rgb,u_fade.a);
        else if (u_bias.w > 1.5) rgb += u_fade.rgb;
        else rgb *= u_fade.rgb;
    }
    gl_FragColor = vec4(saturate(rgb),max(c.a,u_toneOptions.x));
}
