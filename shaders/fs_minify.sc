$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
uniform vec4 u_filter; // xy = reciprocal size of the 32x18 bright reduction

void main()
{
    // Two bilinearly filtered rows per 8x8 meter texel. Both offsets are
    // symmetric, so the target retains the input's framebuffer orientation.
    vec4 sum = vec4_splat(0.0);
    for(int y=0; y<2; ++y)
    for(int x=0; x<4; ++x)
    {
        vec2 offset = vec2(float(x)-1.5, float(y)*1.2-0.6);
        sum += texture2DLod(s_source, v_texcoord0+offset*u_filter.xy, 0.0);
    }
    gl_FragColor = sum*0.125;
}
