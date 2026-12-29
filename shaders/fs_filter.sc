$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
// xy = sample pitch or Gaussian axis, z = operation, w = brightness threshold
uniform vec4 u_filter;
uniform vec4 u_sigma;

void main()
{
    vec2 uv = v_texcoord0;
    vec2 d = u_filter.xy;
    vec4 c = texture2D(s_source,uv);
    if (u_filter.z < 0.5) // four-tap box reduction
    {
        vec2 e = vec2(d.x,-d.y);
        vec4 a=texture2D(s_source,uv+d);
        vec4 b=texture2D(s_source,uv-d);
        vec4 p=texture2D(s_source,uv+e);
        vec4 q=texture2D(s_source,uv-e);
        c = 0.25*(a+b+p+q);
        if (u_filter.w > 0.0)
        {
            c.a=dot(c.rgb,vec3(0.35,0.45,0.2));
            c.rgb=max(vec3_splat(0.0),max(max(a,b),max(p,q)).rgb-u_filter.w);
        }
    }
    else if (u_filter.z < 1.5) // RGB Gaussians with independent widths
    {
        vec4 weight = vec4_splat(u_filter.w<0.0?2.0:1.0);
        for(int i=1; i<=6; ++i)
        {
            vec4 g = exp(u_sigma*float(i*i));
            c += g*(texture2D(s_source,uv+d*float(i))+texture2D(s_source,uv-d*float(i)));
            weight += 2.0*g;
        }
        c /= weight;
    }
    else if (u_filter.z < 2.5) // blurred premultiplied reflection or SSS
    {
        c *= 0.25;
        c += 0.125*(texture2D(s_source,uv+vec2(d.x,0.0))+texture2D(s_source,uv-vec2(d.x,0.0))+
                    texture2D(s_source,uv+vec2(0.0,d.y))+texture2D(s_source,uv-vec2(0.0,d.y)));
        vec2 e = vec2(d.x,-d.y);
        c += 0.0625*(texture2D(s_source,uv+d)+texture2D(s_source,uv-d)+
                     texture2D(s_source,uv+e)+texture2D(s_source,uv-e));
    }
    gl_FragColor = c;
}
