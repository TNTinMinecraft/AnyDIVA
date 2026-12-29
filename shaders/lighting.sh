#include "layers.sh"
#include "probe.sh"
SAMPLERCUBE(s_gloss0, 9);
SAMPLERCUBE(s_gloss1, 10);
SAMPLERCUBE(s_gloss2, 11);
SAMPLERCUBE(s_gloss3, 12);
SAMPLERCUBE(s_envmap, 13);
SAMPLER2D(s_ripple, 14);
uniform vec4 u_water; // 0 普通材质、1 PUDDLE、2 WATER01，后续为波场缩放和世界 XZ 原点
uniform vec4 u_waterOpt; // 局部环境反射强度、屏幕 UV 扰动幅度

uniform vec4 u_kind;       // 头发、眼球、布料类型、材质反射强度
uniform vec4 u_envKey;     // 环境色乘镜面色，W 表示探针是否可用
uniform vec4 u_envBack;
uniform vec4 u_envDiffuse;
uniform vec4 u_stageMode; // 舞台材质变体、高光图、底图、局部环境图
uniform vec4 u_lampSpec;
uniform vec4 u_npr[7];
uniform vec4 u_charaColor0; // RGB 为角色灯暗端，W 为该演员的 CLOTH_WET，独立于颜色重映射开关。
uniform vec4 u_charaColor1;
SAMPLER2D(s_normalMap, 1);
SAMPLER2D(s_reflect, 4);
SAMPLER2D(s_scatter, 5);

uniform vec4 u_albedo;
uniform vec4 u_emission;
uniform vec4 u_specular;   // RGB 镜面反射率，W 高光指数
uniform vec4 u_detail;     // 凹凸、边缘光、光带、各向异性轴
uniform vec4 u_surface;    // 角色材质、皮肤散射组、地板、无光照
uniform vec4 u_shadowTint;
uniform vec4 u_fog;        // 深度雾起点、非负区间倒数、密度、保留。u_height 保留区间方向
uniform vec4 u_fogColor;
uniform vec4 u_height;
uniform vec4 u_haze;
uniform vec4 u_reflectTint;

// 退化三角形可能给出零长度方向，给倒平方根设下界以免产生非有限值。
vec3 unitVector(vec3 v)
{
    return v * inversesqrt(max(dot(v,v), 0.00000001));
}

#include "ft_light.sh"
uniform vec4 u_ftAmbient;
uniform vec4 u_ftProbe;

#include "ft_material.sh"
#include "ft_item.sh"
#include "ft_eye.sh"
#include "ft_floor.sh"
#include "ft_stage.sh"

#include "mm_material.sh"

// 原版辅助附件的 YZ 为视空间法线加 2，A 为材质标记，深度另行采样。
// contour.sh 把 YZ 压到 XY=(YZ−1)/2，Z 保留标记，W 存线性眼深。
// 两种无效编码不能钳到 [0,1]，否则会在眼球或纯色剪影上生成折痕。
vec4 contourFeatures(vec3 normalIn,float depth,bool remapped)
{
    if(u_surface.x<0.5) return vec4(0.0,0.0,0.0,depth);
    vec2 xy=mul(u_view,vec4(unitVector(normalIn),0.0)).xy*0.5+0.5;
    bool nonSssNpr=u_lightDir.w>0.5&&u_passes.z<0.5;
    bool eye=u_kind.y>0.5;
    float mask=nonSssNpr ? max(u_face.x,u_kind.y) : u_surface.y;
    // glass_eye_nonsss 清除 Shader.y 最高位，仍保留皮肤类标记。
    if(nonSssNpr&&eye) xy=vec2_splat(-0.5);
    else if(u_emission.w<0.15) xy.x=100.0;
    vec3 delta=u_charaColor0.rgb-u_charaColor1.rgb;
    if(nonSssNpr&&remapped&&u_charaColor1.w>=1.0&&dot(delta,delta)==0.0)
        return vec4(100.0,-0.5,1.0,depth);
    return vec4(xy,mix(0.01,1.0,mask),depth);
}

// 两个主颜色通道共用。世界空间完成光照，再叠加反射和雾，最后输出线性 HDR 与覆盖率。
// clipPos.xy/w 定位屏幕，z 是 vs_actor 写入的雾因子。辅助附件保存视空间法线 XY、角色标记和 W。
vec4 shade(out vec4 auxiliary,vec4 worldPos,vec4 clipPos,vec3 normalIn,vec2 uv0,vec2 uv2,
           vec4 tangent,vec4 tint,vec2 ftLight,vec3 ftBasis)
{
    // 0x4D44E0…0x4D45ED 分别按材质与散射开关派发。DSC 99 只影响轮廓。
    bool actor=u_surface.x>0.5;
    bool mmActor=actor&&u_lightDir.w>0.5;
    bool body=actor&&(u_face.x>0.5||u_kind.x>0.5||u_kind.z>0.5);
    bool ftBody=body&&(!mmActor||(u_kind.z>1.5&&u_passes.z>0.5));
    bool item=actor&&!body&&u_kind.y<0.5&&(!mmActor||u_surface.w<0.5);
    bool remapped=actor&&u_surface.w<0.5&&u_charaColor1.w>0.0;
    vec4 base;
    if(item)
    {
        base=ftItemBase(uv0);
        // item_blinnas 只用主图裁剪。角色与道具的 DSC 淡出在裁剪后应用。
        base.a*=tint.a;
    }
    else base=layered(uv0,uv2,tint);
    vec3 n=unitVector(normalIn);
    vec3 t=tangent.xyz;
    vec3 bitan=ftBasis;
    // 导数必须在分支前获取。FT 保留插值后的基向量长度，缺切线的网格仍从 UV 恢复方向和手性。
    vec3 p=dFdx(worldPos.xyz);
    vec3 q=dFdy(worldPos.xyz);
    vec2 du=dFdx(uv0);
    vec2 dv=dFdy(uv0);
    // 舞台 Blinn 和角色共用插值基向量。缺少切线或三角形退化时仍从 UV 恢复。
    bool stageBlinn=!actor && u_surface.w<0.5 && u_stageMode.x==3.0;
    if((ftBody||item||mmActor||(stageBlinn&&u_ftFloor.y>0.5)) && dot(ftBasis,ftBasis)>1e-10)
        n=normalIn;
    else
    {
        float hand=tangent.w;
        t-=n*dot(n,t);
        if(dot(t,t)<1e-10)
        {
            vec3 a=cross(q,n);
            vec3 b=cross(n,p);
            t=a*du.x+b*dv.x;
            hand=sign(dot(cross(n,t),a*du.y+b*dv.y));
        }
        t=unitVector(t);
        bitan=cross(n,t)*hand;
    }
    vec2 map=texture2D(s_normalMap,uv0).xy*2.0-1.0;
    map*=u_detail.x;
    // floor 与 floor_nonsss 都用几何法线照明。法线图只偏移镜面采样，
    // 让高光图的 alpha 同时遮住直射高光和倒影，避免地板整片发亮。
    bool floorSurface=u_surface.z>0.5 && u_surface.x<0.5;
    // MM 皮肤、连裤袜与饰件共用非线性凹凸。发丝和衣料直接叠加切线分量，不重建 Z。
    if(ftBody||item||(mmActor&&(u_face.x>0.5||u_kind.z>1.5)))
    {
        map=1.5*map+vec2_splat(2.0*map.y*map.y*map.y);
        n=unitVector(n+map.x*t+map.y*bitan);
    }
    else if(mmActor) n=unitVector(n+map.x*t+map.y*bitan);
    else if(!floorSurface) n=unitVector(n*sqrt(max(0.001,1.0-dot(map,map)))+map.x*t+map.y*bitan);
    vec4 specMap = texture2D(s_specMap,uv0);
    vec3 spec = specMap.rgb * u_specular.xyz;
    vec3 v = unitVector(u_eye.xyz - worldPos.xyz);
    vec2 screen = clipPos.xy / clipPos.w * vec2(0.5,0.5*u_eye.w) + 0.5;
    float vis = visibility(n,worldPos);
    vec3 shadow=mix(u_shadowTint.rgb,vec3_splat(1.0),vis);
    vec3 l=u_lightDir.xyz;
    vec3 h=unitVector(l+v);
    vec3 albedo=base.rgb*tint.rgb;
    vec3 rgb;
    if(u_water.x>0.5)
    {
        // 水波锚定世界 XZ，按 Water::Data::encode 的中性值 128 解码并淡出边缘。
        // WATER01 法线仍随 A3DA 的材质 UV 移动，两套坐标彼此独立。
        vec2 at=(worldPos.xz-u_water.zw)*(0.5*u_water.y)+0.5;
        vec2 wave=(texture2D(s_ripple,at).rg*255.0-128.0)/127.0;
        wave*=1.0-smoothstep(0.47,0.5,max(abs(at.x-0.5),abs(at.y-0.5)));
        vec3 wn=unitVector(n+vec3(wave.x,0.0,wave.y));
        vec2 distortion=mul(u_view,vec4(wn-unitVector(normalIn),0.0)).xy;
        vec2 mirrored=screen+distortion*vec2(1.0,u_eye.w)*u_waterOpt.y;
        vec3 reflected=texture2D(s_reflect,mirrored).rgb*u_passes.y*u_reflectTint.rgb;
        float edge=pow(1.0-saturate(dot(wn,v)),5.0)*u_detail.y+0.18;
        vec3 indirect=mix(u_fillLight.rgb,stageLighting(wn),u_envKey.w);
        vec3 diffuse=albedo*(indirect*u_keyLight.rgb+max(dot(wn,l),0.0)*u_envDiffuse.rgb)*shadow;
        if(u_water.x>1.5)
        {
            vec4 env=textureCube(s_envmap,reflect(-v,wn));
            reflected+=env.rgb*env.a*25.5*u_waterOpt.x*u_stageMode.w;
            rgb=diffuse+reflected*spec*edge*u_kind.w;
        }
        else
        {
            // PUDDLE 底图 alpha 控制反射强度，零反射区域仍应覆盖下方舞台。
            float mask=texture2D(s_texColor,uv0).a;
            float spot=pow(max(dot(wn,h),0.00001),max(u_specular.w,16.0));
            rgb=diffuse+mask*(reflected*edge*u_kind.w+spec*spot*u_envKey.rgb*shadow);
            base.a=1.0;
        }
    }
    else if(floorSurface) rgb=ftFloor(base.rgb,tint.rgb,n,v,screen,uv0,specMap,vis);
    // stage_blinn、blinn_per_*、lambert、constant 的 nonsss 像素程序与普通版
    // 共用主颜色公式。原版仅 FLOOR、PUDDLE 和 WATER01 绑定平面反射纹理 t15。
    else if(u_surface.x<0.5)
    {
        // stage_blinn_ps 在叠加凹凸后才归一化，先正交化会改变布帘和金属的亮度。
        vec3 stageNormal=stageBlinn && u_ftFloor.y>0.5 ? normalIn : unitVector(normalIn);
        rgb=ftStage(base.rgb,tint,stageNormal,t,bitan,v,uv0,specMap,vis,ftLight,ftBasis);
    }
    else if(u_surface.w>0.5)
    {
        // 角色无光照材质沿用自己的底图，舞台 CONSTANT 由 ftStage 处理缺图回退。
        rgb=albedo*u_albedo.rgb*u_emission.rgb;
    }
    else
    {
        if(ftBody)
        {
            rgb=ftMaterial(base.rgb,n,unitVector(normalIn),t,bitan,v,l,uv2,specMap,spec,vis,screen,uv0,tint.r,ftLight);
        }
        else if(u_kind.y>0.5)
        {
            // 角膜使用未扰动的插值法线，阴影只查询一次。
            float d=ftShadow(vis,dot(normalIn,l));
            // glass_eyes 的巩膜直接读取主贴图，顶点颜色只参与其他材质。
            rgb=ftEye(base.rgb,normalIn,v,d,uv0,uv2,screen,ftLight.x,ftBasis);
        }
        else if(item)
        {
            float d=ftShadow(vis,dot(n,l));
            vec3 diffuse=mmActor ? mmItemDiffuse(n,ftLight.x,d)
                                 : ftIrradiance(n,ftLight.x,d,1.0,u_envKey.w);
            rgb=itemLight(base.rgb,n,v,d,diffuse,specMap);
        }
        else
            rgb=mmMaterial(base.rgb,n,normalIn,t,bitan,v,ftLight,vis,
                           uv0,uv2,screen,specMap,tint.r);
        if(remapped)
        {
            float lum=dot(rgb,vec3(0.2989,0.5866,0.1145));
            // 原始灯光可把权重写到 4。只限制负亮度，保留 HDR 高光。
            rgb=max(vec3_splat(0.0),mix(rgb,mix(u_charaColor0.rgb,u_charaColor1.rgb,lum),u_charaColor1.w));
        }
    }
    // skin_defaults 和 skin_npr1 都只混一次顶点雾。高度雾使用负世界 Y，
    // 不能在深度雾之后按正 Y 再覆盖高处的角色。WATER01 只接受深度雾。
    bool heightMode = u_height.z>0.0001;
    // skin_default、glass_eye 和 NPR1 的末尾 movc 在角色颜色映射与雾色中
    // 选一条。映射后的角色不再叠雾，舞台仍按自身雾模式绘制。
    if(!remapped && (!heightMode || u_water.x<1.5))
        rgb = mix(rgb,heightMode ? u_haze.rgb : u_fogColor.rgb,saturate(clipPos.z));
    // 反源色混合因子为 1−RGB，限制输入可避免 HDR 高亮产生负权重。
    if (u_material.w > 0.5) rgb = saturate(rgb);
    auxiliary=contourFeatures(normalIn,clipPos.w,remapped);
    return vec4(clamp(rgb,0.0,64.0),base.a);
}
