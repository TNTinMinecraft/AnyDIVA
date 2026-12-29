uniform vec4 u_face;
uniform vec4 u_fillDir;
uniform vec4 u_fillLow;
uniform vec4 u_fillHigh;
uniform vec4 u_fillRange;
SAMPLER2D(s_specMap, 2);
SAMPLER2D(s_shadow, 3);
uniform vec4 u_lightDir;   // xyz key light direction, w toon
uniform vec4 u_keyLight;   // rgb intensity, w song lightness
uniform vec4 u_fillLight;
uniform vec4 u_eye;        // w texture-space y sign
uniform vec4 u_passes;     // shadows, reflect, scatter, homogeneous depth
uniform mat4 u_shadowMatrix;
uniform vec4 u_shadowDelta;  // 第二组投影的裁剪空间平移
uniform vec4 u_shadowRegion; // 双分区、查询第一组、查询第二组、非 SSS 的 NPR 深度

// 只采样当前分区，超出投影和有效深度的点对两条过滤链均返回白色。
vec2 shadowTerms(vec3 pos,float side)
{
    vec2 uv = pos.xy * vec2(0.5, u_eye.w*0.5) + 0.5;
    float z = mix(pos.z, pos.z*0.5+0.5, u_passes.w);
    vec2 depthMask = texture2D(s_shadow,uv).rg;
    float inside = step(max(abs(pos.x),abs(pos.y)),1.0)*step(0.0,z)*step(z,1.0);
    inside *= step(0.0,side*pos.x);
    z=mix(z,z*0.5+0.5,u_shadowRegion.w);
    float strength=mix(1.0,u_emission.w,u_surface.x);
    float esm=exp2(min(0.0,(depthMask.x-z)*2296.7705*strength));
    return mix(vec2_splat(1.0),vec2(esm,depthMask.y),inside);
}

// 角色仅使用本组 t19 的高斯深度。舞台分别合并两组深度和遮罩，最后用覆盖率限制阴影。
float visibility(vec3 normal, vec4 worldPos)
{
    if(u_passes.x<0.5) return 1.0;
    vec3 pos=mul(u_shadowMatrix,vec4(worldPos.xyz,1.0)).xyz;
    vec2 terms=vec2_splat(1.0);
    if(u_shadowRegion.y>0.5) terms=shadowTerms(pos,-u_shadowRegion.x);
    if(u_shadowRegion.z>0.5) terms=min(terms,shadowTerms(pos+u_shadowDelta.xyz,1.0));
    return max(terms.x,terms.y*(1.0-u_surface.x));
}

// FT 的主颜色与散射预通道都用主光夹角限制自阴影。
float ftShadow(float vis, float nl)
{
    return mix(1.0,min(vis,pow(saturate(1.0+nl),4.0)),u_passes.x);
}

// 先混合两档漫反射探针，保留未乘主灯颜色的值供 MM 的 ADP 曲线使用。
vec3 characterProbe(vec3 n,float shadowWeight,float hasProbe)
{
    vec3 rn=probeVector(n);
    vec3 ambient=mix(textureCubeLod(s_irradiance,rn,1.0).rgb,textureCubeLod(s_irradiance,rn,0.0).rgb,shadowWeight);
    return mix(vec3_splat(0.48),ambient,hasProbe);
}

// 角色补光曲线在材质亮度之前或之后应用，调用者按各自的像素程序决定顺序。
vec3 characterFill(vec3 n)
{
    float fill=saturate((dot(n,u_fillDir.xyz)*0.5+0.5-u_fillRange.x)*u_fillRange.y);
    return mix(u_fillLow.rgb,u_fillHigh.rgb,fill)*u_fillRange.z;
}

// face 由顶点阶段计算，不能再用扰动后的法线重算。
vec3 ftIrradiance(vec3 n,float face,float shadowWeight,float fillMask,float hasProbe)
{
    vec3 ambient=characterProbe(n,shadowWeight,hasProbe);
    return ambient*u_keyLight.rgb+u_fillLight.rgb+face+characterFill(n)*step(0.99,fillMask);
}
