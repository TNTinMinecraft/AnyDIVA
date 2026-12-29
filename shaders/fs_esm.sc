$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
SAMPLER2D(s_aux, 1);
uniform vec4 u_filter;

// 非 SSS 的 NPR 深度在第一次滤波前重映射。后续过滤器读取已变换的值。
float depthAt(vec2 uv)
{
    float z=texture2DLod(s_source,uv,0.0).r;
    return mix(z,z*0.5+0.5,u_filter.w);
}

// 原版 esm_gauss 对深度做两次一维滤波。清空像素只借用相邻有效深度，
// 边缘外的采样以五厘米偏置替代，避免远平面参与角色轮廓的平均。
float gaussDepth(vec2 uv,vec2 stride)
{
    float c=depthAt(uv);
    float bias=0.05/19.9;
    if(c>0.999)
    {
        vec2 z=vec2(depthAt(uv-stride),depthAt(uv+stride));
        vec2 valid=vec2_splat(1.0)-step(vec2_splat(0.999),z);
        return (dot(z,valid)+0.000011)/(valid.x+valid.y+0.00001)+bias;
    }
    vec4 nearWeights=vec4(0.19947114,0.17603266,0.12098536,0.0647588);
    vec4 farWeights=vec4(0.02699548,0.00876415,0.00221592,0.00043634);
    float sum=c*nearWeights.x+0.000011;
    float total=nearWeights.x+0.00001;
    for(int i=1;i<=7;++i)
    {
        vec2 stepUV=stride*float(i);
        float a=depthAt(uv-stepUV);
        float b=depthAt(uv+stepUV);
        int index=i%4;
        float weight=i<4?nearWeights[index]:farWeights[index];
        sum+=weight*((a>0.999?c+bias:a)+(b>0.999?c+bias:b));
        total+=2.0*weight;
    }
    return sum/total;
}

void main()
{
    vec2 uv=v_texcoord0, d=u_filter.xy;
    float z, mask=0.0;
    if(u_filter.z<0.5) z=gaussDepth(uv,d);
    else if(u_filter.z<1.5)
    {
        // 舞台取邻域最小深度，遮罩走独立的 512 平方贴图。
        vec2 e=vec2(d.x,-d.y);
        z=min(min(depthAt(uv+d),depthAt(uv-d)),min(depthAt(uv+e),depthAt(uv-e)));
    }
    else if(u_filter.z<2.5)
    {
        // 四分之一分辨率下的九点腐蚀。偏移以原始投影纹素为单位。
        z=depthAt(uv);
        z=min(z,depthAt(uv+d*vec2(-0.5, 1.5)));
        z=min(z,depthAt(uv+d*vec2( 1.5, 0.5)));
        z=min(z,depthAt(uv+d*vec2(-1.5,-0.5)));
        z=min(z,depthAt(uv+d*vec2( 0.5,-1.5)));
        z=min(z,depthAt(uv+d*vec2( 1.5, 2.5)));
        z=min(z,depthAt(uv+d*vec2(-2.5, 1.5)));
        z=min(z,depthAt(uv+d*vec2( 2.5,-1.5)));
        z=min(z,depthAt(uv+d*vec2(-1.5,-2.5)));
    }
    else if(u_filter.z<3.5) z=texture2DLod(s_source,uv,0.0).g;
    else if(u_filter.z<4.5)
    {
        vec2 q=vec2(d.x,-d.y);
        z=0.25*(depthAt(uv+d)+depthAt(uv-d)+depthAt(uv+q)+depthAt(uv-q));
    }
    else
    {
        z=depthAt(uv);
        mask=texture2DLod(s_aux,uv,0.0).r;
    }
    gl_FragColor=vec4(z,mask,0.0,1.0);
}
