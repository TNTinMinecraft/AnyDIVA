$input v_texcoord0, v_normal, v_color0, v_world, v_projected, v_texcoord1, v_tangent, v_ftLight, v_ftBasis
#include <bgfx_shader.sh>
#include "lighting.sh"

// 与不透明通道共用光照和雾，只提交颜色附件，混合因子由 CPU 按材质设置。
void main()
{
    vec4 auxiliary;
    vec4 lit = shade(auxiliary,v_world,v_projected,v_normal,v_texcoord0,v_texcoord1,v_tangent,v_color0,v_ftLight,v_ftBasis);
    // 对齐 Materials.cs 选用的 FT 舞台透明变体。即使 alpha 为零，按 RGB 混合的
    // 灯光仍能改写背景，必须剔除。SKY 走无透明测试的 sky_default，不参与此判断。
    if(u_surface.x<0.5 && u_lightDir.w<0.5 && u_stageMode.x<3.5 && lit.a<=0.0)
        discard;
    gl_FragColor = lit;
}
