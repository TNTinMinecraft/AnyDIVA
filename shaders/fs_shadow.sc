$input v_texcoord0, v_normal, v_color0, v_world, v_projected, v_texcoord1, v_tangent, v_ftLight, v_ftBasis
#include <bgfx_shader.sh>
#include "layers.sh"

void main()
{
    // 阴影只有纹理覆盖率裁剪。忽略场景混合、顶点颜色和非投影层。
    if(u_material.x>0.0)
    {
        float a=u_layers.y>0.5?texture2D(s_opacity,v_texcoord1).a:texture2D(s_texColor,v_texcoord0).a;
        if(a<=u_material.x) discard;
    }
    // gl_FragCoord.z 在各后端都已映射到 0..1，G 通道记录白底黑色剪影。
    gl_FragColor=vec4(gl_FragCoord.z,0.0,0.0,1.0);
}
