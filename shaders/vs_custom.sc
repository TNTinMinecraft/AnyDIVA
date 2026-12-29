$input a_position, a_normal, a_texcoord0, a_texcoord1, a_color0, a_tangent
$output v_texcoord0, v_texcoord1, v_normal, v_color0, v_tangent
#include <bgfx_shader.sh>

// 菜单只显示已蒙皮的演员，固定相机光源，不读取上一场 MV 的舞台常量。
void main()
{
    gl_Position = mul(u_modelViewProj, vec4(a_position, 1.0));
    // 预览只有已蒙皮的角色，世界变换不含舞台的非等比缩放。
    v_normal = mul(u_modelView, vec4(a_normal, 0.0)).xyz;
    v_tangent = vec4(mul(u_modelView, vec4(a_tangent.xyz, 0.0)).xyz, a_tangent.w);
    v_texcoord0 = a_texcoord0;
    v_texcoord1 = a_texcoord1;
    v_color0 = a_color0;
}
