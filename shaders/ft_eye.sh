uniform vec4 u_eyeLocal[3];
uniform vec4 u_eyeCenter; // X 是虹膜倍率 cb4[8].y，W 表示眼球骨骼有效。光学中心由 UV0 确定。

// 将眼骨局部方向转到世界空间。去除角色缩放，保持角膜半径和光程以绑定空间的米为单位。
vec3 ftEyeWorld(vec3 d)
{
    return unitVector(d.x*unitVector(u_eyeLocal[0].xyz)
                     +d.y*unitVector(u_eyeLocal[1].xyz)
                     +d.z*unitVector(u_eyeLocal[2].xyz));
}

// 求视线与椭球的近、远交点距离。退化方向或无解时返回逆序区间，由调用方退回眼白着色。
vec2 ftEyeHits(vec3 p,vec3 d,vec3 invSquare)
{
    float a=dot(d*invSquare,d);
    float b=dot(d*invSquare,p);
    float c=dot(p*invSquare,p)-1.0;
    float disc=b*b-a*c;
    if(disc<0.00000025 || a<0.000001) return vec2(1.0,-1.0);
    float root=sqrt(disc);
    return vec2(-b-root,-b+root)/a;
}

// 用阴影权重混合两档环境高光，direction 已转到探针空间。
vec3 ftEyeGloss(vec3 direction,float weight)
{
    vec3 lo=textureCubeLod(s_gloss2,direction,0.0).rgb;
    vec3 hi=textureCubeLod(s_gloss0,direction,0.0).rgb;
    return mix(lo,hi,weight)*u_lampSpec.rgb*u_envKey.w*u_ftProbe.w;
}

// glass_eye 与 glass_eye_nonsss 的眼白先混合散射色再调亮。虹膜光线另走
// 一次探针和补光，逐曲亮度只作用于补光之前，不影响角膜镜面反射。
vec3 eyeIrradiance(vec3 n,float face,float d,bool iris)
{
    vec3 ambient=characterProbe(n,d,u_envKey.w)*u_keyLight.rgb;
    bool npr=u_lightDir.w>0.5;
    vec3 light=ambient*(npr ? u_npr[0].w : 1.0)+face+u_fillLight.rgb;
    if(iris && npr) light*=u_keyLight.w;
    return light+characterFill(n);
}

// 眼白读取插值法线和屏幕散射。虹膜用后表面法线求光，无需提前采样眼白的 t9 和 t16。
vec3 eyeSclera(vec3 albedo,vec3 n,vec3 v,float d,vec2 screen,float face,vec3 dome,float glint)
{
    vec3 normal=unitVector(n);
    vec3 light=eyeIrradiance(normal,face,d,false);
    vec3 sclera=light;
    if(u_passes.z>0.5)
        sclera=mix(light,texture2DLod(s_scatter,screen,0.0).rgb,u_face.w);
    else if(u_lightDir.w>0.5)
        sclera=mix(light,vec3_splat(1.6),u_face.w);
    if(u_lightDir.w>0.5) sclera*=u_npr[0].x*u_keyLight.w;
    // 眼骨仅旋转法线，保留插值后的长度。缺失眼骨时沿用网格法线。
    if(u_eyeCenter.w>0.5) normal=ftEyeWorld(dome)*length(dome);
    vec3 r=probeVector(reflect(-v,normal));
    return mix(albedo*sclera,ftEyeGloss(r,d),0.06)+glint*light;
}

// 用 UV0 判定角膜覆盖范围。缺失眼骨或光线与虹膜不相交时退回眼白着色。
vec3 ftEye(vec3 albedo,vec3 n,vec3 v,float d,vec2 uv0,vec2 uv2,
           vec2 screen,float face,vec3 dome)
{
    // 眼白高光偏移量按顶点法线插值，保持线性，不能再按像素归一化。
    vec2 viewNormal=mul(u_view,vec4(n,0.0)).xy;
    vec2 glintUV=uv2+viewNormal*vec2(-0.10,0.06);
    float glint=0.9*texture2D(s_specMap,glintUV).a*u_stageMode.y;
    vec2 xy=(uv0-0.5)*vec2(-5.0,5.0);
    float radius2=dot(xy,xy);
    if(radius2>0.96 || u_eyeCenter.w<0.5)
        return eyeSclera(albedo,n,v,d,screen,face,dome,glint);

    // 视线穿过角膜前表面，在后侧椭球上求虹膜采样位置。
    vec3 outer=vec3(2500.0,1736.11108,12345.6787);
    vec3 inner=vec3(2500.0,1736.11108,40000.0);
    vec3 lens=vec3(10000.0,6944.44434,15625.0);
    vec3 p=vec3(xy*vec2(0.020,0.024),0.009*sqrt(max(0.0,1.0-radius2)));
    vec3 normalLocal=unitVector(p*outer);
    vec3 viewLocal=unitVector(vec3(dot(v,unitVector(u_eyeLocal[0].xyz)),
                                   dot(v,unitVector(u_eyeLocal[1].xyz)),
                                   dot(v,unitVector(u_eyeLocal[2].xyz))));
    float nv=saturate(dot(viewLocal,normalLocal));
    vec3 ray=-0.689655185*viewLocal+
             (0.689655185*nv-sqrt(0.524375737+0.475624263*nv*nv))*normalLocal;
    float distanceIn=ftEyeHits(p,ray,inner).y;
    vec3 hit=p+distanceIn*ray;
    if(distanceIn<=0.0 || hit.z>0.0)
        return eyeSclera(albedo,n,v,d,screen,face,dome,glint);

    vec2 irisUV=hit.xy*vec2(-10.0,8.3333333)+0.5;
    vec3 iris=texture2DLod(s_texColor,irisUV,0.0).rgb;
    vec3 front=ftEyeWorld(normalLocal);
    vec3 reflected=probeVector(reflect(-v,front));
    vec3 glass=ftEyeGloss(reflected,d);
    if(u_stageMode.w>0.5)
    {
        vec3 env=textureCubeLod(s_envmap,reflected,0.0).rgb;
        glass=max(vec3_splat(0.0),7.0*env*env-0.5)*u_lampSpec.rgb*u_ftProbe.w;
    }
    float coat=min(2.0*u_kind.w,0.03373594+0.96626406*pow(1.0-nv,5.0));
    vec3 lensPos=p+vec3(0.0,0.0,0.004);
    float lensHit=ftEyeHits(lensPos,ray,lens).x;
    vec3 highlight=vec3_splat(0.0);
    vec3 pigment=iris;
    if(lensHit>=0.0 && lensHit<distanceIn)
    {
        vec3 lensNormal=unitVector((lensPos+lensHit*ray)*lens);
        vec3 lensRay=probeVector(ftEyeWorld(reflect(ray,lensNormal)));
        highlight=0.1*iris*ftEyeGloss(lensRay,1.0);
        distanceIn=lensHit;
        pigment*=0.75;
    }

    vec3 backNormal=unitVector(-hit*inner);
    vec3 back=ftEyeWorld(backNormal);
    vec3 lit=eyeIrradiance(back,face,d,true);
    vec3 absorption=122.629074*(1.0-u_albedo.rgb);
    vec3 transmittance=exp2(-distanceIn*absorption);
    vec3 diffuse=0.95*pigment*lit;
    if(u_lightDir.w>0.5) diffuse*=u_npr[0].x*u_eyeCenter.x;
    vec3 base=mix(transmittance*diffuse,glass,coat)+glint*lit;

    // 追踪一次眼内反射。超过临界角时保留内部反射项，跳过出射光采样。
    vec3 bounce=reflect(ray,backNormal);
    float distanceOut=ftEyeHits(hit,bounce,outer).y;
    vec3 exitPos=hit+distanceOut*bounce;
    if(distanceOut<=0.0 || exitPos.z<0.0) return base;
    vec3 exitNormal=unitVector(exitPos*outer);
    float cosine=saturate(dot(bounce,exitNormal));
    float k=2.1025*cosine*cosine-1.1025;
    if(k<0.000001) return 0.85*base;
    vec3 outgoing=1.45*bounce-(1.45*cosine-sqrt(k))*exitNormal;
    vec3 transmitted=ftEyeGloss(probeVector(ftEyeWorld(outgoing)),d);
    transmitted*=iris*exp2(-distanceOut*absorption)*saturate(0.2*dot(iris,iris)-0.02);
    return base+highlight+(1.0-coat)*transmittance*transmitted;
}
