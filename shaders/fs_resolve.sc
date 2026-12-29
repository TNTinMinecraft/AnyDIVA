$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
uniform vec4 u_filter;

void main()
{
    vec2 ratio = u_filter.xy/u_filter.zw;
    if (ratio.x == 2.0 && ratio.y == 2.0)
    {
        // A bilinear sample at the common corner covers four equal texels.
        gl_FragColor = texture2D(s_source,v_texcoord0);
    }
    else
    {
        vec2 lo = floor(v_texcoord0*u_filter.zw)*ratio;
        vec2 hi = lo+ratio;
        vec4 sum = vec4_splat(0.0);
        for (int y=0; y<3; ++y)
        for (int x=0; x<3; ++x)
        {
            vec2 p = floor(lo)+vec2(float(x),float(y));
            vec2 w = max(vec2_splat(0.0),min(p+1.0,hi)-max(p,lo));
            sum += texture2D(s_source,(p+0.5)/u_filter.xy)*(w.x*w.y);
        }
        gl_FragColor = sum/(ratio.x*ratio.y);
    }
}
