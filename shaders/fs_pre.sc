$input v_texcoord0, v_normal, v_color0, v_world, v_projected, v_texcoord1, v_tangent, v_ftLight, v_ftBasis
#include <bgfx_shader.sh>
#include "layers.sh"


uniform vec4 u_plane;
uniform vec4 u_albedo;
uniform vec4 u_emission;
uniform vec4 u_surface;
uniform vec4 u_prepass;
uniform vec4 u_ftProbe;
#include "probe.sh"
#include "ft_light.sh"
#define FT_MIRROR_PASS 1
#include "ft_floor.sh"

void main()
{
    vec4 c = layered(v_texcoord0,v_texcoord1,v_color0);
    if (dot(u_plane.xyz,u_plane.xyz)>0.5)
    {
        // simple_reflectac 和 simple_reflectcs 都在镜像后的世界坐标上裁剪。
        // v_world 保留镜像前的位置，因此顶点着色器镜像过的角色需要反转有符号距离。
        float side = dot(u_plane,v_world);
        if (u_prepass.z>0.5) side = -side;
        if (side < 0.002*u_lightDir.w) discard;
    }
    vec3 n = v_normal*inversesqrt(max(0.0000001,dot(v_normal,v_normal)));
    float nl = dot(n, u_lightDir.xyz);
    vec3 irradiance = mix(vec3_splat(0.48),textureCubeLod(s_irradiance,probeVector(n),0.0).xyz,u_prepass.y);
    if(u_prepass.x>0.5)
    {
        // sss_skins_ps 对非散射表面仍写入 (0,0,0,0.01)，区分头发等遮挡和未覆盖背景。
        // 皮肤、眼白与透薄织物使用 1.0 覆盖，后续扩散滤波按该 alpha 加权。
        float mask = u_surface.y;
        float coverage=ftShadow(visibility(n,v_world),nl);
        float fillMask=texture2D(s_specMap,v_texcoord0).a;
        vec3 lit=ftIrradiance(n,v_ftLight.x,coverage,fillMask,u_prepass.y);
        // sss_skins_ps 在扩散前叠加背光。阴影区保留三成，绿色透射率按原始材质程序取 0.9。
        // CHARA_LUCE_SCALE 将 IBL 头部的角色光转换为场景常量 cb1[28]，不再乘主灯颜色。
        float through=0.3*v_ftLight.y*(0.3+0.7*coverage*fillMask);
        lit+=u_ftProbe.rgb*vec3(1.0,0.9,1.0)*(CHARA_LUCE_SCALE*through*u_prepass.y);
        gl_FragColor=vec4(lit*mask,max(mask,0.01));
    }
    // 两种画风的 simple_reflectac 代理都按翻转后的法线取舞台光，不再叠加主材质自发光。
    else if(u_lightDir.w<0.5 || u_prepass.z<0.5) gl_FragColor=ftMirror(c,v_color0.rgb,n);
    else
    {
        vec3 lit=mix(stageLighting(n)*u_prepass.y,irradiance,u_surface.x)+u_keyLight.rgb*max(0.0,nl);
        vec3 radiance=mix(lit+u_emission.rgb,u_emission.rgb,u_surface.w);
        gl_FragColor = vec4(c.rgb*v_color0.rgb*u_albedo.rgb*radiance*c.a,c.a);
    }
}
