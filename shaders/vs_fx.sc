$input a_position, a_texcoord0, a_color0, a_texcoord1
$output v_texcoord0, v_color0, v_texcoord1, v_world
#include <bgfx_shader.sh>

uniform vec4 u_fxSpace; // screen, reversed near depth, unused, unused
void main()
{
    vec4 p = mul(u_modelViewProj, vec4(a_position,1.0));
    if (u_fxSpace.x > 0.5)
        p = vec4(a_position.xy * vec2(1.0/640.0,-1.0/360.0) + vec2(-1.0,1.0),u_fxSpace.y,1.0);
    gl_Position = p;
    v_world = vec4(a_position,p.w);
    v_color0 = a_color0;
    v_texcoord0 = a_texcoord0;
    v_texcoord1 = a_texcoord1;
}
