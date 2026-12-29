$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
SAMPLER2D(s_aux, 1);
SAMPLER2D(s_soft, 2);
uniform vec4 u_filter;
uniform vec4 u_focus;

#include "contour.sh"
#include "dof.sh"

void main()
{
    vec2 uv = v_texcoord0;
    vec4 c;
    if      (u_filter.z < -0.5) c = contourInk(uv);
    else if (u_filter.z < 0.5) c = contourMask(uv);
    else if (u_filter.z < 2.5) c = dofComposite(uv);
    else if (u_filter.z < 3.5) c = dofTile(uv);
    else if (u_filter.z < 4.5) c = dofDownsample(uv);
    else                       c = dofFilter(uv);
    gl_FragColor = c;
}
