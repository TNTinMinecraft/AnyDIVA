$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
SAMPLER2D(s_aux, 1);
SAMPLER2D(s_faceVisibility, 2);
uniform vec4 u_filter;
uniform vec4 u_heads[4]; // uv centre, projected radius, metering weight
uniform vec4 u_pitch;

float spot(vec2 uv,vec2 offset)
{
    return texture2DLod(s_aux,uv+offset,0.0).a;
}

void main()
{
    float total = 0.0;
    if (u_filter.z < 0.5)
    {
        // 一次完成原版 4×4 测光，避免先将四个象限各自截为半精度。
        // 各点位于 8×8 图中相邻四个纹素的交点，按角、边、中心加权。
        for (int y = 0; y < 4; ++y)
        {
            for (int x = 0; x < 4; ++x)
            {
                vec2 uv = (vec2(float(x),float(y)) + 0.5) * 0.25;
                float wx = x == 0 || x == 3 ? -0.1 : 0.1;
                float wy = y == 0 || y == 3 ? -0.1 : 0.1;
                total += (1.0 + wx + wy)*texture2DLod(s_source,uv,0.0).a;
            }
        }
        total *= 0.0625;
        float weight=1.0;
        for(int i=0;i<4;++i)
        {
            vec4 h=u_heads[i];
            if(h.w>0.0)
            {
                vec2 d=h.z*u_pitch.xy;
                float m=4.0*(spot(h.xy,vec2_splat(0.0))+spot(h.xy,d*vec2(0.0,1.0)));
                m+=3.0*(spot(h.xy,d*vec2(-1.25,1.5))+spot(h.xy,d*vec2(1.25,1.5))+spot(h.xy,d*vec2(0.0,2.25)));
                m+=2.0*(spot(h.xy,d*vec2(-1.5,0.5))+spot(h.xy,d*vec2(1.5,0.5)));
                total+=m*(h.w/23.1);
                weight+=h.w;
            }
        }
        total/=weight;
    }
    else if (u_filter.z < 1.5)
    {
        // 整行重测优先于遮挡。普通更新使用两拍前的结果，未通过时保留原行。
        vec4 old = texture2D(s_aux,v_texcoord0);
        bool seed = u_filter.w < 0.0;
        float permit = 1.0;
        for (int i = 0; i < 6; ++i)
            permit = min(permit,texture2DLod(s_faceVisibility,vec2((float(i)+0.5)/6.0,0.5),0.0).b);
        float next = old.g;
        if (seed || permit > 0.5)
        {
            // R 存亮度，G 存下一写入位置，BA 存用于诊断的时间索引。
            // -2 为独立起播，-1 为镜头硬切。硬切保留环相位并推进一次。
            if (seed || floor(v_texcoord0.x * 32.0) == next)
            {
                old.r = texture2D(s_source,vec2(0.5,0.5)).r;
                old.ba = u_filter.xy;
            }
            old.g = u_filter.w < -1.5 || next >= 31.0 ? 0.0 : next + 1.0;
        }
        gl_FragColor = old;
        return;
    }
    else
    {
        for(int i=0; i<16; ++i)
            total += texture2DLod(s_source,vec2((float(i)+0.5)/16.0,0.25),0.0).r;
        total *= 0.0625;
    }
    gl_FragColor = vec4(vec3_splat(total),1.0);
}
