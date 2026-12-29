$input v_texcoord0, v_texcoord1, v_normal, v_color0, v_tangent
#include <bgfx_shader.sh>
#include "mm_color.sh"
SAMPLER2D(s_customBase, 0);
SAMPLER2D(s_customMask, 1);
SAMPLER2D(s_customSecond, 2);
SAMPLER2D(s_customSpec, 3);
SAMPLER2D(s_customNormal, 4);
uniform vec4 u_customDetail; // 法线图、高光图、发束轴类型、服装
uniform vec4 u_customOptions; // 透明度来源、裁剪阈值、MM、头发高光
uniform vec4 u_customTint; // 无贴图颜色、材质透明度
uniform vec4 u_customLayers; // 第二层组合、脸部、眼球、透明批次

// 预览用固定柔光和侧面补光。片元输出直通颜色，由混合阶段一次性预乘。
void main()
{
    vec4 base = texture2D(s_customBase, v_texcoord0);
    if (u_customLayers.x > 0.5)
    {
        vec4 layer = texture2D(s_customSecond, v_texcoord1);
        if (u_customLayers.x < 1.5) base.rgb = mix(base.rgb, layer.rgb, layer.a);
        else if (u_customLayers.x < 2.5) base *= layer;
        else base.rgb += layer.rgb;
    }
    float coverage = u_customOptions.x < 0.5 ? 1.0 : base.a;
    if (u_customOptions.x > 1.5)
        coverage = texture2D(s_customMask, v_texcoord1).a;
    coverage *= u_customTint.a * v_color0.a;
    if (coverage < u_customOptions.y) discard;
    vec3 original = normalize(v_normal);
    vec3 t = v_tangent.xyz - original * dot(original, v_tangent.xyz);
    t *= inversesqrt(max(1e-8, dot(t, t)));
    vec3 b = cross(original, t) * v_tangent.w;
    vec2 bump = (2.0 * texture2D(s_customNormal, v_texcoord0).xy - 1.0) * u_customDetail.x;
    vec3 n = normalize(original + t * bump.x + b * bump.y);
    vec3 light = normalize(vec3(0.50, 0.83, 0.25));
    vec3 halfDir = normalize(light + vec3(0.0,0.0,1.0));
    float l = dot(n, light);
    float rim = pow(1.0 - abs(clamp(n.z, -1.0, 1.0)), 4.0);
    vec3 albedo = base.rgb * u_customTint.rgb;
    vec3 color = albedo * (0.85 + 0.32 * l);
    if (u_customLayers.z > 0.5)
    {
        // 眼白反光贴图使用第二套 UV，与舞台共用视空间偏移。
        vec2 glintUV = v_texcoord1 + v_normal.xy * vec2(-0.10, 0.06);
        color = albedo + 0.9 * u_customDetail.y * texture2D(s_customSpec, glintUV).a;
    }
    else if (u_customLayers.y > 0.5)
        color = albedo * mix(vec3(0.92,0.79,0.87),vec3_splat(1.04),smoothstep(-0.4,0.25,l));
    else if (u_customOptions.w > 0.5)
    {
        // MM 保留两档发色和发束亮带。FT 保留原始纹理和连续漫反射。
        if (u_customOptions.z > 0.5)
            color = mmHairColor(mmCrYCb(texture2DLod(s_customBase,v_texcoord0,3.0).rgb), n, 1.0);
        vec3 axis = mmStrandAxis(v_texcoord0, original, t, b, u_customDetail.x, u_customDetail.z);
        if (u_customDetail.z > 0.5 && dot(axis,axis) > 1e-8)
        {
            float stripe = pow(saturate(1.05-abs(dot(halfDir,normalize(axis)))),12.0);
            color = mix(color,vec3_splat(1.0),stripe * mix(0.36,0.70,u_customOptions.z));
        }
    }
    else
    {
        if (u_customOptions.z > 0.5 && u_customDetail.w > 0.5)
        {
            vec3 c = mmCrYCb(albedo);
            vec3 dark = mmRgb(vec3(1.2*c.x,0.8*c.y,0.8*c.z));
            color = mix(dark,mmClothBright(c),pow(saturate(l),0.3));
        }
        vec3 gloss = texture2D(s_customSpec,v_texcoord0).rgb * u_customDetail.y;
        color += 0.22 * gloss * pow(saturate(dot(n,halfDir)),32.0);
    }
    color += vec3(0.045,0.07,0.09) * rim;
    gl_FragColor = vec4(color, u_customLayers.w > 0.5 ? coverage : 1.0);
}
