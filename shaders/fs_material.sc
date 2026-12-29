$input v_texcoord0, v_color0

#include <bgfx_shader.sh>

#include "sample_material.sh"

void main()
{
    gl_FragColor = sampleMaterial(v_texcoord0, v_color0);
}
