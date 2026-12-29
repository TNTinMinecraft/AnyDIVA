$input v_texcoord0
#include <bgfx_shader.sh>

SAMPLER2D(s_source, 0);
uniform vec4 u_filter;
uniform vec4 u_skinWeights[36];

void addTap(vec2 uv, vec3 weight, inout vec3 light, inout vec3 total)
{
    vec4 tap = texture2DLod(s_source, uv, 0.0);
    vec3 covered = weight * tap.a;
    light += tap.rgb * covered;
    total += covered;
}

void main()
{
    vec2 uv = v_texcoord0;
    // min 与 gauss 两个通道在不扩散时保留完整的 RGBA，覆盖率只决定核权重。
    vec4 center = texture2DLod(s_source, uv, 0.0);
    if (u_filter.z < 0.5)
    {
        // The original min pass chooses the largest coverage. Ties keep
        // the earlier sample, so a fully covered center is already final.
        if (center.a < 1.0)
        {
            vec2 dx = vec2(2.0*u_filter.x, 0.0);
            vec2 dy = vec2(0.0, 2.0*u_filter.y);
            vec4 tap = texture2DLod(s_source, uv-dx, 0.0);
            if (tap.a > center.a) center = tap;
            tap = texture2DLod(s_source, uv+dx, 0.0);
            if (tap.a > center.a) center = tap;
            tap = texture2DLod(s_source, uv-dy, 0.0);
            if (tap.a > center.a) center = tap;
            tap = texture2DLod(s_source, uv+dy, 0.0);
            if (tap.a > center.a) center = tap;
        }
        gl_FragColor = center;
        return;
    }
    if (center.a < 0.5)
    {
        gl_FragColor = center;
        return;
    }

    vec3 light = center.rgb * u_skinWeights[0].rgb + vec3_splat(0.00001);
    vec3 total = u_skinWeights[0].rgb + vec3_splat(0.00001);
    // Mirror each quadrant tap once across either nonzero axis. The center
    // contributes once, each axis tap twice and each interior tap four times.
    for (int y=0; y<6; ++y)
    {
        for (int x=0; x<6; ++x)
        {
            vec3 weight = u_skinWeights[y*6+x].rgb;
            if (max(weight.r, max(weight.g, weight.b)) < 0.00000001) break;
            if (x != 0 || y != 0)
            {
                vec2 delta = vec2(float(x), float(y)) * u_filter.xy;
                addTap(uv+delta, weight, light, total);
                if (x != 0) addTap(uv+vec2(-delta.x, delta.y), weight, light, total);
                if (y != 0)
                {
                    addTap(uv+vec2(delta.x, -delta.y), weight, light, total);
                    if (x != 0) addTap(uv-delta, weight, light, total);
                }
            }
        }
    }
    gl_FragColor = vec4((light/total) * vec3(1.0, 0.96, 1.0), 1.0);
}
