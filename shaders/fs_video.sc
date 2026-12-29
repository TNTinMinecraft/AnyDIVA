$input v_texcoord0, v_color0
#include <bgfx_shader.sh>
#include "video.sh"

void main()
{
    gl_FragColor=vec4(readVideo(v_texcoord0),1.0)*v_color0;
}
