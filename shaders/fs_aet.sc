$input v_texcoord0, v_color0
#include <bgfx_shader.sh>
SAMPLER2D(s_texColor, 0);
SAMPLER2D(s_spriteMask, 1);
uniform vec4 u_spriteRows[4];

void main()
{
    vec3 p=vec3(v_texcoord0,1.0);
    vec2 uv=vec2(dot(u_spriteRows[0].xyz,p),dot(u_spriteRows[1].xyz,p));
    vec2 cut=vec2(dot(u_spriteRows[2].xyz,p),dot(u_spriteRows[3].xyz,p));
    vec4 bounds=vec4(uv,cut);
    if(any(lessThan(bounds,vec4_splat(0.0))) || any(greaterThanEqual(bounds,vec4_splat(1.0)))) discard;
    float opacity=v_color0.a*texture2DLod(s_spriteMask,cut,0.0).a;
    gl_FragColor=texture2DLod(s_texColor,uv,0.0)*opacity;
}
