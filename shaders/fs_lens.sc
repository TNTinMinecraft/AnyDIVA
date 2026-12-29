$input v_texcoord0
#include <bgfx_shader.sh>

SAMPLER2D(s_source, 0);
SAMPLER2D(s_aux, 1);
SAMPLER2D(s_sun, 2);
SAMPLER2D(s_ghost, 5);
SAMPLER2D(s_visible, 6);
uniform vec4 u_filter;
uniform vec4 u_sunCenter; // clip xy, linear distance, screen y sign
uniform vec4 u_sunRadius; // projected xy, aspect correction and shaft scale
uniform vec4 u_sunColor;
uniform vec4 u_flare;
uniform vec4 u_ghostShape[16]; // axial offset, width, transmission, atlas tile

float visibleAt(vec2 p)
{
    float depth=texture2DLod(s_aux,clamp(p,0.001,0.999),0.0).a;
    return depth<0.001 || depth>=u_sunCenter.z ? 1.0 : 0.0;
}
vec2 rotatePoint(vec2 p, vec2 axis)
{
    return vec2(p.x*axis.x-p.y*axis.y,dot(p,axis.yx));
}
// 仅太阳本体和镜头鬼影参与 HDR 缩图与测光。光晕和射线在色调映射阶段合成。
void main()
{
    vec2 signUV=vec2(1.0,u_sunCenter.w);
    vec2 ndc=u_sunCenter.xy;
    vec2 uv=v_texcoord0;
    if(u_filter.z<0.5)
    {
        vec2 samples=vec2_splat(0.0);
        for(int y=0;y<8;++y)
        for(int x=0;x<8;++x)
        {
            vec2 p=(vec2(float(x),float(y))-3.5)*0.25;
            if(dot(p,p)<1.0)
            {
                vec2 center=0.5+ndc*0.5*signUV;
                vec2 radius=p*u_sunRadius.xy*signUV/0.55;
                samples+=vec2(visibleAt(center+radius*0.05),visibleAt(center+radius*0.5));
            }
        }
        samples=saturate(samples/52.0);
        gl_FragColor=vec4(dot(samples,vec2(0.45,0.55)),samples.x,samples.x,1.0);
    }
    else
    {
        vec4 color=texture2D(s_source,uv);
        vec3 visibility=texture2D(s_visible,vec2_splat(0.5)).rgb;
        vec2 xy=(2.0*uv-1.0)*signUV;
        vec2 offset=xy-ndc;
        // 7011、7813、7943 的太阳可见性半径分别为参照半径的 0.1 和 1 倍，
        // 实际绘制取 0.55 倍。此处使用 C++ 传入的半径，遮挡核也沿用同一单位。
        vec2 sun=offset/u_sunRadius.xy;
        if(max(abs(sun.x),abs(sun.y))<1.0)
        {
            float mask=texture2DLod(s_sun,sun*0.35+0.5,0.0).a;
            // sun_vs 将四边形映射到纹理中心的 70%，sun_ps 剔除 alpha < 0.01 的外圈。
            if (mask<0.01) mask=0.0;
            vec3 energy=mask<0.5?vec3_splat(mask*2.0):u_sunColor.rgb*mask;
            color.rgb+=energy*visibleAt(uv)*u_sunColor.w;
        }
        if(u_flare.z>0.0)
        {
            float angle=atan2(ndc.y,ndc.x)-1.57079633;
            vec2 axis=vec2(cos(angle),-sin(angle));
            vec2 extent=vec2(0.5,0.5*u_sunRadius.z);
            for(int i=0;i<16;++i)
            {
                vec4 data=u_ghostShape[i];
                vec2 local=rotatePoint((xy-ndc*data.x)*extent,axis)/data.y+0.5;
                if(max(abs(local.x-0.5),abs(local.y-0.5))<=0.5)
                {
                    vec2 tile=vec2(mod(data.w,2.0),floor(data.w*0.5));
                    color.rgb+=texture2DLod(s_ghost,(tile+local)*0.5,0.0).rgb*data.z*visibility.b*u_flare.z;
                }
            }
        }
        gl_FragColor=color;
    }
}
