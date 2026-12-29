// MM 的 NPR1 与 NPR1 nonsss 共用材质入口。u_passes.z 表示本次绘制是否启用 SSS。
// coverage 已包含 ESM 和背光夹角，关闭角色阴影时应等于 1，避免再用 N·L 压暗一次。

// nonsss 的 ADP 以两级探针亮度插值，曲线作用于向量长度，权重为零时保留白光。
vec3 mmProbe(vec3 n,float coverage,float weight)
{
    if(weight<=0.0) return vec3_splat(1.0);
    vec3 c=characterProbe(n,coverage,u_envKey.w);
    vec4 p=u_npr[6];
    float curve=saturate((length(c)/max(0.0001,p.z)-p.w)/max(0.0001,1.0-p.w));
    float gray=p.x*mix(p.y,1.0,curve);
    c=mix(c,vec3_splat(gray),max(0.0,u_npr[5].w));
    return mix(vec3_splat(1.0),c,weight);
}

// 发丝的亮带只继承主灯、探针和顶点脸部光。完整散射版跳过 ADP 漫反射探针。
vec3 mmKeyLight(vec3 n,float coverage,float face,float weight)
{
    vec3 base=u_keyLight.rgb*u_npr[0].w;
    if(u_passes.z>0.5) return base+face;
    return base*mmProbe(n,coverage,weight)+face;
}

// nonsss 的方向补光只进入漫反射。完整散射版不使用该组常量。
vec3 mmDiffuseLight(vec3 n,vec3 key)
{
    return u_passes.z>0.5 ? key : key+characterFill(n);
}

#include "mm_color.sh"

// skin_npr1 的散射图仅用于暗部一端，亮部固定为 1.04。nonsss 直接从皮肤探针取漫反射。
vec3 mmSkin(vec3 color,vec3 n,vec3 v,float face,float coverage,vec2 screen,float specAlpha)
{
    vec3 shade=vec3(0.90,0.77,0.88);
    vec3 diffuse;
    if(u_passes.z>0.5)
    {
        vec3 soft=texture2D(s_scatter,screen).rgb;
        shade=mix(soft*shade,vec3_splat(1.04),0.4+0.6*coverage);
        diffuse=shade*(u_keyLight.rgb+face)+u_fillLight.rgb;
    }
    else
    {
        shade=mix(shade,vec3_splat(1.04),0.2+0.8*coverage);
        vec3 key=mmKeyLight(n,coverage,face,u_npr[4].x);
        diffuse=(shade*mmDiffuseLight(n,key)+u_fillLight.rgb)*u_keyLight.w;
    }
    // 皮肤的高光图 alpha 调整环境反射遮蔽。暗部与亮部各自混合两档预滤波高光。
    float mask=coverage*mix(1.0,specAlpha,u_stageMode.y);
    float wet=0.015*u_charaColor0.w;
    float gloss=0.1+15.0*wet;
    vec3 r=probeVector(reflect(-v,n));
    vec3 low=mix(textureCubeLod(s_gloss3,r,1.0).rgb,textureCubeLod(s_gloss2,r,0.0).rgb,gloss);
    vec3 high=mix(textureCubeLod(s_gloss1,r,1.0).rgb,textureCubeLod(s_gloss0,r,0.0).rgb,gloss);
    float edge=pow(saturate(1.0-dot(unitVector(1.25*n-0.25*v),v)),5.0);
    float shine=(0.033+wet+0.3*edge)*(0.3+0.7*mask)*mix(u_npr[1].x,1.0,u_passes.z);
    return 0.98*color*diffuse+mix(low,high,mask)*u_lampSpec.rgb*shine*u_envKey.w*u_ftProbe.w;
}

// hair_npr1 以低频底色划分两档发色，再用发束轴控制高光宽度和方向。径向发束取 XZZ。
vec3 mmHair(vec2 uv,vec3 n,vec3 original,vec3 tangent,vec3 bitangent,vec3 v,float face,float coverage)
{
    vec3 ycc=mmCrYCb(texture2DLod(s_texColor,uv,3.0).rgb);
    vec3 color=mmHairColor(ycc,n,coverage);
    vec3 key=mmKeyLight(n,coverage,face,u_npr[4].y);
    float gain=u_keyLight.w*u_npr[5].x;
    // hair_npr1 和 nonsss 均直接使用低频发色，不套用布料湿润系数 cb2[34].x。
    vec3 result=(color*mmDiffuseLight(n,key)+u_fillLight.rgb)*gain;
    if(u_detail.w<0.5) return result;

    vec3 axis=mmStrandAxis(uv,original,tangent,bitangent,u_detail.x,u_detail.w);
    float stripe=pow(saturate(1.05-abs(dot(unitVector(v+u_lightDir.xyz),unitVector(axis)))),12.0);
    stripe*=0.25+0.75*coverage;
    if(u_passes.z>0.5) return mix(result,vec3_splat(1.0),stripe*0.7);
    // nonsss 高光向当前灯光颜色收敛。ADP 允许关闭亮带，完全黑场时也要避免除零。
    vec3 highlight=(key+u_fillLight.rgb)*gain;
    float amount=saturate(1.2*u_npr[5].z/max(0.0001,length(highlight)));
    return mix(result,highlight,stripe*amount);
}

// 两套衣料程序共享低饱和度的蓝差补偿。nonsss 的亮度和蓝差只乘 0.8，
// 仅 cloth_npr1 另有减暗、亮度下限与冷色曲线。输入顺序为 Cr、Y、Cb。
vec3 mmClothShadowColor(vec3 c)
{
    float neutral=max(0.0,0.12-sqrt(dot(c.xz,c.xz)+0.000001));
    float blue=c.z+0.5*neutral;
    if(u_passes.z<0.5) return mmRgb(vec3(c.x*1.2,c.y*0.8,blue*0.8));
    blue=1.2*blue+0.01;
    return mmRgb(vec3(c.x*1.2,max(0.1,c.y*0.8-0.15),max(blue,0.4*blue+0.04)));
}

// 向光面的亮度和色差采用幂函数。按投影覆盖率与法线方向在明暗色之间插值。
vec3 mmCloth(vec3 base,vec3 n,vec3 v,float face,float coverage)
{
    vec3 c=mmCrYCb(base*(1.0-0.4*u_charaColor0.w));
    vec3 dark=mmClothShadowColor(c);
    vec3 bright=mmClothBright(c);
    float ramp=pow(saturate(dot(n,u_lightDir.xyz)),0.3);
    vec3 color=mix(dark,bright,coverage*ramp);
    vec3 key=mmKeyLight(n,coverage,face,u_npr[4].z);
    vec3 diffuse=(color*mmDiffuseLight(n,key)+u_fillLight.rgb)*u_keyLight.w;
    // 预设版使用固定半角向量，无散射版跟随主灯。只对含高光图的材质启用亮斑。
    vec3 light=mix(u_lightDir.xyz,vec3(-0.66666667,0.66666667,-0.33333333),u_passes.z);
    float shine=pow(saturate(abs(dot(n,unitVector(v+light)))+0.05),1000.0);
    // W of g_npr_cloth_spec_color is shared by NPR1 and NPR1 nonsss.
    shine*=max(0.05,1.2*coverage-0.5)*u_npr[1].y;
    return mix(diffuse,vec3_splat(1.0),shine*u_stageMode.y);
}

// tights_npr1_nonsss 由主图 alpha 和 UV2 控制织物厚度，覆盖区域仍参与深度测试。
vec3 mmTights(vec3 base,vec3 n,vec3 v,vec2 ftLight,float coverage,vec2 uv,vec2 uv2,float bend,vec4 specMap)
{
    float nv=saturate(dot(n,v));
    float mask=u_layers.y>0.5?layerMask(uv2):1.0;
    float density=mix(1.0,mask,saturate(bend));
    float weave=texture2D(s_texColor,uv).a*(0.5+0.5*density);
    float thickness=density*(u_ftAmbient.a*2.0+0.01);
    float opacity=saturate(thickness/(nv*inversesqrt(1.00001-nv*nv)+0.000001));
    float weight=mix(weave,1.0,opacity);
    vec3 diffuse=textureCubeLod(s_irradiance,probeVector(n),0.0).rgb;
    vec3 light=mix(vec3_splat(0.48),diffuse,u_envKey.w)*u_keyLight.rgb*(0.35+0.65*coverage);
    light+=ftLight.x+u_fillLight.rgb+characterFill(n);
    vec3 result=0.96*mix(vec3(0.97,0.84,0.78),base*(1.0-0.4*u_charaColor0.w),weight)*light;
    vec3 r=probeVector(reflect(-v,n));
    float gloss=max(0.0,(u_specular.w-16.0)/112.0);
    float fresnel=pow(1.0-nv,5.0)*(0.3+0.7*coverage)*u_detail.y;
    vec3 low=mix(textureCube(s_gloss3,r).rgb,textureCube(s_gloss2,r).rgb,gloss);
    vec3 high=mix(textureCube(s_gloss1,r).rgb,textureCube(s_gloss0,r).rgb,gloss);
    vec4 reflection=mix(vec4_splat(1.0),specMap,u_stageMode.y);
    result+=mix(low,high,coverage)*u_lampSpec.rgb*u_envKey.w*weight
            *(u_specular.rgb*(0.18+fresnel)*reflection.rgb+0.02*u_charaColor0.w*u_ftProbe.w);
    if(u_stageMode.w>0.5)
        result+=textureCube(s_envmap,r).rgb*u_kind.w*reflection.a*(0.5+0.5*coverage);
    // tights_npr1_nonsss 在最后叠加顶点透光项，和普通 tights 共用 cb1[28]。
    vec3 through=u_ftProbe.rgb*(CHARA_LUCE_SCALE*ftLight.y*u_detail.z);
    return result+0.5*coverage*pow(saturate(1.0-nv*nv),8.0)*through;
}

// item_blinn 的 cb4[0].x 控制亮度。开启 SSS 时也要保留该倍率，
// 仅关闭 ADP 探针曲线。直接求漫反射避免先计算 FT 再减回原光照。
vec3 mmItemDiffuse(vec3 n,float face,float coverage)
{
    vec3 probe=u_passes.z>0.5 ? characterProbe(n,coverage,u_envKey.w)
                               : mmProbe(n,coverage,u_npr[4].w);
    vec3 diffuse=probe*u_keyLight.rgb*u_npr[0].w;
    return (diffuse+face+u_fillLight.rgb)*u_keyLight.w+characterFill(n);
}

// 眼球和饰物在公共入口处理。开启 SSS 时连裤袜也已派给普通 tights。
vec3 mmMaterial(vec3 color,vec3 n,vec3 original,vec3 tangent,vec3 bitangent,vec3 v,
                vec2 ftLight,float vis,vec2 uv,vec2 uv2,vec2 screen,vec4 specMap,float bend)
{
    float coverage=ftShadow(vis,dot(n,u_lightDir.xyz));
    if(u_face.x>0.5) return mmSkin(color,n,v,ftLight.x,coverage,screen,specMap.a);
    if(u_kind.x>0.5) return mmHair(uv,n,original,tangent,bitangent,v,ftLight.x,coverage);
    if(u_kind.z>1.5) return mmTights(color,n,v,ftLight,coverage,uv,uv2,bend,specMap);
    return mmCloth(color,n,v,ftLight.x,coverage);
}
