$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
SAMPLER2D(s_aux, 1);
uniform vec4 u_filter;

// FXAA 只比较亮度。MLAA 需要保留等亮度色块之间的彩色边缘。
float luma(vec2 uv)
{
    return dot(texture2D(s_source,uv).rgb,vec3(0.30,0.59,0.11));
}

// 复现 mlaa_edge_ps 的严格门限，分别与左邻和 +Y 邻像素比较。
float edgeAt(vec3 center, vec2 uv)
{
    vec3 delta = abs(texture2D(s_source,uv).rgb-center);
    return max(delta.r,max(delta.g,delta.b)) > 0.15 ? 1.0 : 0.0;
}

// 三次双线性采样各覆盖两个像素。0.75 表示仅第一个连续，1 表示两个都连续。
// 一遇断点便忽略后续采样，返回沿指定方向的连续边长，取值为 0 到 6 像素。
float edgeLength(vec2 uv, vec2 direction, vec2 channel)
{
    float a = dot(texture2DLod(s_source,uv+1.25*direction,0.0).rg,channel);
    float b = dot(texture2DLod(s_source,uv+3.25*direction,0.0).rg,channel);
    float c = dot(texture2DLod(s_source,uv+5.25*direction,0.0).rg,channel);
    float count = max(a-0.5,0.0);
    if (a >= 0.9)
    {
        count += max(b-0.5,0.0);
        if (b >= 0.9) count += max(c-0.5,0.0);
    }
    return floor(count*4.0+0.5);
}

// C# RenderPasses.AreaWeights 的单侧三角面积，a、b 为中心到两端的像素距离。
float triangleArea(float a, float b)
{
    return a == b ? 0.125/(2.0*a+1.0) : max(0.0,b-a)*0.5/(a+b+1.0);
}

// 直接计算原 35×35 RG8 面积表的一个元素，免于额外分配或上传查找纹理。
// 原表按 y、x 次序解码。端点的横穿边分别编码为 0、1、3、4，2 不可达。
vec2 areaWeights(vec2 lengths, vec2 crossing)
{
    float a = lengths.y;
    float b = lengths.x;
    float left = floor(crossing.y*4.0+0.5);
    float right = floor(crossing.x*4.0+0.5);
    float d = min(6.0,a+b);
    float lo = triangleArea(a,b);
    float hi = triangleArea(b,a);
    vec2 area = vec2(0.0,0.0);
    if (left == 0.0 || right == 0.0)
    {
        float n = left == 0.0 ? b : a;
        float single = triangleArea(n,2.0*d-n);
        if (left+right == 1.0) area.y = single;
        if (left+right == 3.0) area.x = single;
    }
    else if (left == right)
    {
        if (left == 1.0) area.y = lo+hi;
        if (left == 3.0) area.x = lo+hi;
    }
    else
    {
        area = left == 1.0 || right == 3.0 ? vec2(hi,lo) : vec2(lo,hi);
    }
    return floor(area*255.99998)/255.0;
}

// 较长的一条边控制该像素。两轴等长时不混色，以免模糊拐角和单像素细节。
// RG 是沿 Y 轴的两侧权重，BA 是沿 X 轴的两侧权重，通道顺序对应 mlaa_area_ps。
vec4 mlaaWeights(vec2 uv, vec2 dx, vec2 dy, vec2 edge)
{
    vec2 h = vec2(0.0,0.0);
    vec2 v = vec2(0.0,0.0);
    if (edge.y > 0.5)
    {
        h.x = edgeLength(uv,-dx,vec2(0.0,1.0));
        h.y = edgeLength(uv, dx,vec2(0.0,1.0));
    }
    if (edge.x > 0.5)
    {
        v.x = edgeLength(uv,-dy,vec2(1.0,0.0));
        v.y = edgeLength(uv, dy,vec2(1.0,0.0));
    }
    if (h.x+h.y == v.x+v.y) return vec4(0.0,0.0,0.0,0.0);
    vec2 crossing;
    if (h.x+h.y > v.x+v.y)
    {
        crossing.x = texture2DLod(s_source,uv-h.x*dx+0.25*dy,0.0).x;
        crossing.y = texture2DLod(s_source,uv+(h.y+1.0)*dx+0.25*dy,0.0).x;
        return vec4(areaWeights(h,crossing),0.0,0.0);
    }
    crossing.x = texture2DLod(s_source,uv-0.25*dx-(v.x+1.0)*dy,0.0).y;
    crossing.y = texture2DLod(s_source,uv-0.25*dx+v.y*dy,0.0).y;
    return vec4(0.0,0.0,areaWeights(v,crossing));
}

// 对应 mlaa_blend_ps。相邻像素分别持有共享边另一侧的权重，不能再整体归一化。
vec4 mlaaResolve(vec2 uv, vec2 dx, vec2 dy, vec4 center)
{
    vec4 w = texture2D(s_aux,uv);
    w.y = texture2D(s_aux,uv-dy).y;
    w.w = texture2D(s_aux,uv+dx).w;
    float total = w.x+w.y+w.z+w.w;
    if (total == 0.0) return center;
    return center*(1.0-total)
        + texture2DLod(s_source,uv-dy,0.0)*w.y
        + texture2DLod(s_source,uv+dy,0.0)*w.x
        + texture2DLod(s_source,uv+dx,0.0)*w.w
        + texture2DLod(s_source,uv-dx,0.0)*w.z;
}

// u_filter.xy 是当前内部缓冲区的像素步长，z 依次选择三个 MLAA 通道或独立 FXAA。
void main()
{
    vec2 uv = v_texcoord0;
    vec2 dx = vec2(u_filter.x,0.0);
    vec2 dy = vec2(0.0,u_filter.y);
    vec4 c = texture2D(s_source,uv);
    if (u_filter.z < 0.5)
        c = vec4(edgeAt(c.rgb,uv-dx),edgeAt(c.rgb,uv+dy),0.0,0.0);
    else if (u_filter.z < 1.5)
        c = mlaaWeights(uv,dx,dy,c.xy);
    else if (u_filter.z < 2.5)
        c = mlaaResolve(uv,dx,dy,c);
    else
    {
        float m = luma(uv);
        float nw = luma(uv-dx+dy);
        float ne = luma(uv+dx+dy);
        float sw = luma(uv-dx-dy);
        float se = luma(uv+dx-dy);
        float lo = min(m,min(min(nw,ne),min(sw,se)));
        float hi = max(m,max(max(nw,ne),max(sw,se)));
        if (hi-lo >= max(0.025,hi*0.095))
        {
            vec2 axis = vec2(sw+se-nw-ne,nw+sw-ne-se);
            float limit = max(0.03125*(nw+ne+sw+se),0.0078125);
            axis = clamp(axis/(min(abs(axis.x),abs(axis.y))+limit),-6.0,6.0)*u_filter.xy;
            vec3 a = 0.5*(texture2D(s_source,uv-axis/6.0).rgb+texture2D(s_source,uv+axis/6.0).rgb);
            vec3 b = 0.5*a+0.25*(texture2D(s_source,uv-0.5*axis).rgb+texture2D(s_source,uv+0.5*axis).rgb);
            float level = dot(b,vec3(0.30,0.59,0.11));
            c.rgb = mix(c.rgb, level<lo || level>hi ? a : b, 0.84);
        }
    }
    gl_FragColor = c;
}
