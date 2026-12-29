// 皮肤、头发和衣料共用漫反射探针。ftLight 保存按顶点插值的面部补光与轮廓透光。
vec3 ftMaterial(vec3 albedo,vec3 n,vec3 n0,vec3 t,vec3 b,vec3 v,vec3 l,vec2 uv2,
                vec4 specMap,vec3 spec,float vis,vec2 screen,vec2 uv0,float weaveBend,vec2 ftLight)
{
    // DSC 50 的参数按材质解释。皮肤保留底色，仅改变光泽探针混合和镜面亮度。
    float wet=u_charaColor0.w;
    float nv=saturate(dot(n,v));
    float nl=dot(n,l);
    float d=ftShadow(vis,nl);
    vec3 r=probeVector(reflect(-v,n));
    float a=mix(1.0,specMap.a,u_stageMode.y);
    vec3 light=ftIrradiance(n,ftLight.x,d,mix(1.0,a,u_face.x),u_envKey.w);
    if(u_face.x>0.5)
    {
        // skin_defaults 只读取 t16.rgb。覆盖率已参与扩散滤波，材质混合不再判断 alpha。
        if(u_passes.z>0.5)
        {
            float weight=u_face.w*(0.25+0.75*sqrt(nv));
            light=mix(light,texture2D(s_scatter,screen).rgb,weight);
        }
        float mask=d*a;
        float skinGloss=0.1+15.0*0.015*wet;
        vec3 low=mix(textureCubeLod(s_gloss3,r,1.0).rgb,textureCubeLod(s_gloss2,r,0.0).rgb,skinGloss);
        vec3 high=mix(textureCubeLod(s_gloss1,r,1.0).rgb,textureCubeLod(s_gloss0,r,0.0).rgb,skinGloss);
        float fresnel=pow(saturate(1.0-dot(unitVector(1.25*n-0.25*v),v)),5.0);
        vec3 shine=mix(low,high,mask)*u_lampSpec.rgb*(0.3+0.7*mask)*(0.022+0.2*fresnel+0.015*wet);
        return 0.98*albedo*light+shine*u_envKey.w*u_ftProbe.w;
    }
    // 发丝、布料和连裤袜先压低底色，再按各材质的高光贴图顺序叠加湿润反光。
    albedo*=1.0-0.4*wet;
    float wetShine=0.02*wet*u_ftProbe.w;
    // 原始顶点光已按视线和主灯方向计算，材质强度在整个批次内保持不变。
    float edge=ftLight.y*u_detail.z;
    vec3 through=u_ftProbe.rgb*(CHARA_LUCE_SCALE*edge);
    spec=mix(u_specular.rgb,spec,u_stageMode.y);
    if(u_kind.x>0.5)
    {
        vec3 axis=u_detail.w<1.5&&u_detail.x>0.0?t:b;
        // 原始 hair_defaults.vert 以 XZZ 分量构造放射状发束的切线。
        if(u_detail.x>0.0 && u_detail.w>2.5)
        {
            vec2 radial=2.0*uv0-1.0;
            vec3 direction=t*radial.x+b*radial.y+0.01*n0;
            axis=direction.xzz;
        }
        axis=unitVector(axis-n*dot(n,axis));
        float tl=dot(axis,l),tv=dot(axis,v);
        float longitudinal=sqrt(max(0.0,(1.01-tl*tl)*(1.01-tv*tv)));
        float front=0.18*saturate(0.3+0.7*nl)*pow(saturate(longitudinal-tl*tv),u_specular.w)*d;
        float back=0.05*saturate(0.3-0.7*nl)*pow(saturate(longitudinal+tl*tv),u_specular.w);
        if(u_layers.x< -0.5) through*=texture2D(s_second,uv2).rgb;
        vec3 result=albedo*light*(0.75+0.25*(1.01-tl*tl));
        // hair_defaults 在乘高光图和材质镜面色之前合入湿润项，深色发束也保留原有色调。
        result+=(front*u_envKey.rgb+back*u_envBack.rgb+vec3_splat(wetShine))*spec;
        float signedNV=dot(n,v);
        return result+through*(0.5*pow(saturate(1.0-signedNV*signedNV),8.0)*d);
    }
    float gloss=max(0.0,(u_specular.w-16.0)/112.0);
    float diffuseWeight=saturate(1.3-3.0*dot(spec,vec3_splat(1.0)));
    float rim=pow(1.0-nv,5.0);
    float fresnel=rim*(0.3+0.7*d)*u_detail.y;
    float envFactor=1.0+10.0*fresnel;
    float envWet=0.0;
    float specWeight=1.0;
    float grazing=saturate(1.0-nv*nv);
    vec3 edgeLight;
    vec3 diffuse;
    if(u_kind.z>1.5)
    {
        // tightss.frag 在弯曲关节处减薄织物。白色遮罩保持原始厚度。
        float mask=u_layers.y>0.5?layerMask(uv2):1.0;
        float density=mix(1.0,mask,saturate(weaveBend));
        float weave=texture2D(s_texColor,uv0).a*(0.5+0.5*density);
        float thickness=(2.0*u_ftAmbient.a+0.01)*density;
        float opacity=saturate(thickness/(nv*inversesqrt(1.00001-nv*nv)+0.000001));
        specWeight=mix(weave,1.0,opacity);
        // tightss 的散射只进入织物下的皮肤。织物本身保留未扩散光照。
        vec3 skinLight=light;
        if(u_passes.z>0.5)
            skinLight=mix(texture2D(s_scatter,screen).rgb,light,0.3);
        diffuse=mix(skinLight*vec3(0.97,0.84,0.78),albedo*light,specWeight);
        edgeLight=0.5*d*pow(grazing,8.0)*through;
        envFactor=1.0;
    }
    else if(u_detail.w>0.5)
    {
        vec3 rn=probeVector(n);
        vec3 strand=probeVector(t);
        strand=unitVector(strand-rn*dot(strand,rn));
        vec3 axis=unitVector(mix(strand,rn,0.4*u_detail.w-0.3));
        vec3 rv=probeVector(v);
        r=reflect(rv,axis);
        float alignment=dot(axis,rv);
        fresnel=u_detail.y*pow(abs(0.1-0.9*alignment),4.0);
        envFactor=1.0+2.0*fresnel;
        float perpendicular=sqrt(max(0.0,1.00001-alignment*alignment));
        float blend=(1.0-perpendicular)*(0.5+0.1*u_detail.w);
        // cloth_anisos.frag 的背向补光分摊给有色漫反射和不受底色影响的边缘光。
        float edgeWeight=0.5*(0.4+0.6*vis)*pow(grazing,4.0)*u_detail.z*perpendicular;
        edgeLight=textureCubeLod(s_irradiance,-rv,0.0).rgb*(edgeWeight*u_envKey.w);
        diffuse=mix(albedo,u_ftAmbient.rgb,blend)*(light+edgeLight);
    }
    else
    {
        light+=through*(0.75*vis*pow(grazing,4.0)*diffuseWeight);
        // cloth_defaults 以材质环境色 alpha 决定原始光权重，普通不透光衣料省去 t16。
        if(u_passes.z>0.5 && u_ftAmbient.a!=1.0)
            light=mix(texture2D(s_scatter,screen).rgb,light,u_ftAmbient.a);
        diffuse=albedo*light;
        edgeLight=rim*(0.2-0.1*dot(v,l))*vec3_splat(diffuseWeight);
        // cloth_defaults 把湿润项同时加到镜面颜色和局部环境图权重。
        // cloth_anisos 和 tightss 只更新 RGB，环境贴图的 alpha 继续使用原始值。
        envWet=wetShine;
        // 普通布料先检查未乘材质贴图的亮度，湿润时允许基准高光为零的布料反光。
        specWeight=max(step(0.01,dot(u_specular.rgb,vec3(0.30,0.59,0.11))),step(0.1,wet));
    }
    vec3 low=mix(textureCube(s_gloss3,r).rgb,textureCube(s_gloss2,r).rgb,gloss);
    vec3 high=mix(textureCube(s_gloss1,r).rgb,textureCube(s_gloss0,r).rgb,gloss);
    vec3 shine=mix(low,high,d)*u_lampSpec.rgb*u_envKey.w*(spec*(0.18+fresnel)+vec3_splat(wetShine))*specWeight;
    if(u_stageMode.w>0.5)
        shine+=textureCube(s_envmap,r).rgb*(u_kind.w*a*envFactor+envWet)*(0.5+0.5*d);
    return 0.96*diffuse+shine+edgeLight;
}
