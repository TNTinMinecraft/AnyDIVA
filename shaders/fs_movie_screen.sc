$input v_texcoord0
#include <bgfx_shader.sh>
#include "video.sh"

uniform vec4 u_filter;

// Stage materials sample one RGB image. The three CPU-decoded I420 planes
// are top-down even when render targets have a bottom-left origin.
void main()
{
    vec2 uv=vec2(v_texcoord0.x,mix(v_texcoord0.y,1.0-v_texcoord0.y,u_filter.x));
    gl_FragColor=vec4(readVideo(uv),1.0);
}
