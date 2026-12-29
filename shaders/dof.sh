// F2 lens settings are in scene units. All disk offsets are authored at
// 720 lines, independent of the scene resolution and supersampling factor.
vec2 dofPixel()
{
    return vec2(u_filter.x/abs(u_filter.y),1.0)/720.0;
}

float dofDepth(vec2 uv)
{
    float z = texture2DLod(s_aux,uv,0.0).w;
    return z > 0.0 ? z : 6000.0;
}

float dofRadius(float depth)
{
    float delta = max(0.0,abs(depth-u_focus.x)-u_focus.y)/max(u_focus.z,0.01);
    return max(0.0,8.0*u_focus.w)*(1.0-exp(-4.5*delta*delta));
}

// The largest defocus in a 20x20 tile occurs at one of its depth extrema.
vec4 dofTile(vec2 uv)
{
    vec2 pixel = abs(u_filter.xy);
    float nearZ = 6000.0;
    float farZ = 0.0;
    LOOP for (int y=0;y<20;++y)
    {
        LOOP for (int x=0;x<20;++x)
        {
            float depth = dofDepth(uv+(vec2(float(x),float(y))-9.5)*pixel);
            nearZ = min(nearZ,depth);
            farZ = max(farZ,depth);
        }
    }
    return vec4(nearZ,max(dofRadius(nearZ),dofRadius(farZ)),0.0,1.0);
}

vec2 dofDepthRange(vec2 uv)
{
    vec2 pixel = abs(u_filter.xy);
    vec2 lo = (floor(uv/pixel-0.5)+0.5)*pixel;
    float a = dofDepth(lo);
    float b = dofDepth(lo+vec2(pixel.x,0.0));
    float c = dofDepth(lo+vec2(0.0,pixel.y));
    float d = dofDepth(lo+pixel);
    return vec2(min(min(a,b),min(c,d)),max(max(a,b),max(c,d)));
}

vec4 dofDownsample(vec2 uv)
{
    float depth = dofDepthRange(uv).y;
    float radius = dofRadius(depth);
    vec3 total = texture2DLod(s_source,uv,0.0).rgb;
    float weight = 1.0;
    if (radius > 0.001)
    {
        vec2 stepUV = dofPixel()*(radius/3.0);
        vec2 axis = vec2(1.0,0.0);
        UNROLL for (int i=0;i<8;++i)
        {
            vec2 tap = uv+axis*stepUV;
            vec2 dz = abs(dofDepthRange(tap)-depth);
            float w = 1.0/(1.0+max(dz.x,dz.y));
            total += w*texture2DLod(s_source,tap,0.0).rgb;
            weight += w;
            axis = 0.70710678*vec2(axis.x-axis.y,axis.y+axis.x);
        }
    }
    // Store the presort radius alongside linear RGB. Its inverse disk area
    // is cheap to reconstruct, so no additional MRT attachment is needed.
    return vec4(pow(abs(total/weight),vec3_splat(2.2)),radius);
}

float dofInvArea(float radius)
{
    return 0.318309886/max(0.5,radius*radius);
}

vec4 dofFilter(vec2 uv)
{
    vec2 size = floor(1.0/abs(u_filter.xy)+0.5);
    vec2 tilePitch = 1.0/ceil(size/20.0);
    float tileRadius = 0.0;
    UNROLL for (int y=-1;y<=1;++y)
    {
        UNROLL for (int x=-1;x<=1;++x)
        {
            vec2 tileUV = uv+tilePitch*vec2(float(x),float(y));
            tileRadius = max(tileRadius,texture2DLod(s_aux,tileUV,0.0).y);
        }
    }
    // The 7x7 concentric-square pattern has 8, 16 and 24 equally spaced
    // samples on its three rings. Rotate the tap incrementally per ring.
    vec2 pitch = 1.0/ceil(size*0.5);
    vec4 center = texture2DLod(s_source,uv,0.0);
    vec4 sum = vec4(center.rgb,1.0)*dofInvArea(center.a);
    if (tileRadius > 0.001)
    {
        LOOP for (int ring=1;ring<=3;++ring)
        {
            vec2 rotateBy = ring==1 ? vec2(0.70710678,0.70710678) :
                            ring==2 ? vec2(0.92387953,0.38268343) : vec2(0.96592583,0.25881905);
            float dist = min(tileRadius,8.0)*float(ring)/3.0;
            vec2 offset = vec2(dist,0.0);
            LOOP for (int i=0;i<ring*8;++i)
            {
                vec2 tap = uv+dofPixel()*offset;
                tap = (floor(tap/pitch)+0.5)*pitch;
                vec4 sampleValue = texture2DLod(s_source,tap,0.0);
                float w = saturate(1.0+(min(sampleValue.a,8.0)-dist)/3.0);
                if (dist <= 3.0) w = w*w*w*w;
                sum += vec4(sampleValue.rgb,1.0)*(w*dofInvArea(sampleValue.a));
                offset = rotateBy.x*offset+rotateBy.y*vec2(-offset.y,offset.x);
            }
        }
    }
    float coverage = saturate(sum.a*(2.0/49.0)/dofInvArea(tileRadius));
    vec3 color = sum.rgb*(coverage/max(sum.a,0.0001));
    // RGBA16F can hold integers through 2048 exactly. Pack six bits of
    // radius and five bits of coverage for the point-sampled resolve.
    float packedA = 32.0*floor(min(tileRadius,8.0)*7.875+0.5)+floor(coverage*31.0+0.5);
    return vec4(color,packedA);
}

vec3 dofMedian(vec3 a,vec3 b,vec3 c)
{
    return max(min(a,b),min(max(a,b),c));
}

void dofRow(vec2 uv,vec2 dx,out vec3 low,out vec3 middle,out vec3 high)
{
    vec3 a = texture2DLod(s_soft,uv-dx,0.0).rgb;
    vec3 b = texture2DLod(s_soft,uv,0.0).rgb;
    vec3 c = texture2DLod(s_soft,uv+dx,0.0).rgb;
    low = min(a,min(b,c));
    high = max(a,max(b,c));
    middle = dofMedian(a,b,c);
}

vec4 dofComposite(vec2 uv)
{
    vec4 scene = texture2DLod(s_source,uv,0.0);
    float radius = dofRadius(dofDepth(uv));
    float packedA = texture2DLod(s_soft,uv,0.0).a;
    float tile = floor(packedA/32.0);
    float coverage = (packedA-tile*32.0)/31.0;
    float density = dofInvArea(radius);
    float sharp = 1.0-density-mix(density,dofInvArea(tile/7.875),coverage);
    sharp = saturate(4.0*(1.0-sharp*sharp)-0.2);
    if (sharp >= 1.0) return scene;

    // A component-wise median rejects isolated disk highlights before
    // compositing. Alpha remains the original full-resolution coverage.
    vec2 dx = vec2(dofPixel().x,0.0);
    vec2 dy = vec2(0.0,dofPixel().y);
    vec3 lo0,lo1,lo2,mid0,mid1,mid2,hi0,hi1,hi2;
    dofRow(uv-dy,dx,lo0,mid0,hi0);
    dofRow(uv,dx,lo1,mid1,hi1);
    dofRow(uv+dy,dx,lo2,mid2,hi2);
    vec3 blur = dofMedian(max(lo0,max(lo1,lo2)),dofMedian(mid0,mid1,mid2),min(hi0,min(hi1,hi2)));
    vec3 color = mix(blur,pow(abs(scene.rgb),vec3_splat(2.2)),sharp);
    return vec4(pow(abs(color),vec3_splat(1.0/2.2)),scene.a);
}
