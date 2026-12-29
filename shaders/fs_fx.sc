$input v_texcoord0, v_color0, v_texcoord1, v_world
#include <bgfx_shader.sh>
SAMPLER2D(s_texColor, 0);
SAMPLER2D(s_second, 1);
SAMPLERCUBE(s_irradiance, 8);
SAMPLERCUBE(s_gloss0, 9);
uniform vec4 u_eye;
uniform vec4 u_lightDir;
uniform vec4 u_keyLight;
uniform vec4 u_lampSpec;
uniform vec4 u_envBack;
uniform vec4 u_fx; // 贴图组合方式（−2 叶片、−1 单图）、透明阈值、雾类型、FxBlend 枚举
uniform vec4 u_fog;
uniform vec4 u_fogColor;

// 从 UV2 解码 weather.cc 写入的八面体世界法线。探针缺失时按视线夹角近似明暗。
vec3 leafLight(vec3 texel,vec3 tint,vec2 oct,vec3 position)
{
    vec3 n=vec3(oct,1.0-abs(oct.x)-abs(oct.y));
    n.xy-=sign(n.xy)*saturate(-n.z);
    n=normalize(n);
    vec3 v=normalize(u_eye.xyz-position);
    float nv=saturate(dot(n,v));
    if(u_keyLight.w<0.5) return texel*tint*(0.76+0.24*nv);

    // 对应 leaf_particle。透射取角色背光，漫反射和镜面反射分别取舞台的两张环境图。
    float back=saturate(0.5-0.5*dot(v,u_lightDir.xyz));
    vec3 transmitted=u_envBack.rgb*(3.414213419*0.5*nv*nv*back*back*back);
    vec3 diffuse=textureCubeLod(s_irradiance,n,0.0).rgb*u_keyLight.rgb;
    vec3 reflected=textureCube(s_gloss0,reflect(-v,n)).rgb*u_lampSpec.rgb;
    float f=1.001-nv;
    return ((diffuse+transmitted)*texel+transmitted)*tint
         + (0.5*texel+0.1)*reflected*(0.1+0.9*f*f*f*f*f);
}

// 双纹理粒子先合成颜色，再应用顶点色与雾。仅叶片复用 UV2，提前剔除透明区域以跳过光照。
void main()
{
    vec4 c=texture2D(s_texColor,v_texcoord0);
    if(u_fx.x>=0.0)
    {
        vec4 b=texture2D(s_second,v_texcoord1);
        if(u_fx.x<0.5) c.rgb=mix(c.rgb,b.rgb,b.a);
        else if(u_fx.x<1.5) c*=b;
        else if(u_fx.x<2.5) c=vec4(c.rgb+b.rgb,c.a*b.a);
        else c.rgb*=b.rgb*(b.a+0.004);
    }
    if(u_fx.x< -1.5)
    {
        c.a*=v_color0.a;
        if(c.a<=u_fx.y) discard;
        c.rgb=leafLight(c.rgb,v_color0.rgb,v_texcoord1,v_world.xyz);
    }
    else c*=v_color0;
    c.a=saturate(c.a);
    // GLITTER_ALPHA_TEST 的比较为小于 0.5。通过时写满覆盖，不再按 alpha 做第二次混合。
    if(u_fx.w==5.0)
    {
        if(c.a<u_fx.y) discard;
        c.a=1.0;
    }
    else if(c.a<=u_fx.y) discard;
    // vs_fx.sc 传入世界 Y 和裁剪 W。这条粒子路径沿用自身的雾坐标约定。
    float d=u_fx.z>1.5?v_world.y:v_world.w;
    float fog=saturate((d-u_fog.x)*u_fog.y)*u_fog.z;
    c.rgb=mix(c.rgb,u_fogColor.rgb,saturate(fog));
    // 正片叠底和滤色的混合因子直接读取 RGB，先按覆盖率向各自的中性色白和黑插值。
    if(u_fx.w==2.0) c.rgb=mix(vec3_splat(1.0),c.rgb,c.a);
    if(u_fx.w==4.0) c.rgb=saturate(c.rgb*c.a);
    gl_FragColor=vec4(clamp(c.rgb,0.0,128.0),c.a);
}
