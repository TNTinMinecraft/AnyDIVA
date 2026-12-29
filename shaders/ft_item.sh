// item_blinn 只采主颜色图。眉毛等材质的第二张图不参与舞台式混色，透明剪裁取主图 alpha。
vec4 ftItemBase(vec2 uv)
{
    vec4 color=u_stageMode.z>0.5?texture2D(s_texColor,uv):u_albedo;
    if(color.a<u_material.x) discard;
    return color;
}

// item_blinn 和 item_blinn_nonsss 先分别求漫反射。自发光、镜面和局部反射
// 在逐曲亮度之后叠加，两种程序都不能对这些分量再乘一次亮度。
vec3 itemLight(vec3 color,vec3 n,vec3 v,float d,vec3 diffuse,vec4 specMap)
{
    vec3 result=0.96*color*(diffuse+u_emission.rgb);
    vec3 r=probeVector(reflect(-v,n));
    float fresnel=pow(1.0-saturate(dot(n,v)),5.0)*(0.3+0.7*d)*u_detail.y;
    bool specular=dot(u_specular.rgb,vec3(0.30,0.59,0.11))>=0.01;
    vec4 mask=specular&&u_stageMode.y>0.5 ? specMap : vec4_splat(1.0);
    if(specular)
    {
        // 阴影只限制超过 3 的亮部，与皮肤使用四张预滤波图的方式不同。
        float gloss=max(0.0,(u_specular.w-16.0)/112.0);
        vec3 env=mix(textureCube(s_gloss1,r).rgb,textureCube(s_gloss0,r).rgb,gloss);
        env=mix(min(env,vec3_splat(3.0)),env,d);
        result+=env*u_lampSpec.rgb*u_envKey.w*(0.18+fresnel)*u_specular.rgb*mask.rgb;
    }
    if(u_stageMode.w>0.5)
        result+=textureCube(s_envmap,r).rgb*u_kind.w*mask.a*(1.0+10.0*fresnel)*(0.5+0.5*d);
    return result;
}
