$input v_texcoord0, v_normal, v_color0, v_world, v_projected, v_texcoord1, v_tangent, v_ftLight, v_ftBasis
#include <bgfx_shader.sh>
#include "lighting.sh"

void main()
{
    vec4 auxiliary;
    vec4 lit = shade(auxiliary,v_world,v_projected,v_normal,v_texcoord0,v_texcoord1,v_tangent,v_color0,v_ftLight,v_ftBasis);
    gl_FragData[0] = vec4(lit.rgb, 1.0);
    gl_FragData[1] = auxiliary;
}
