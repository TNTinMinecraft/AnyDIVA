$input a_position, a_normal, a_texcoord0, a_color0, a_texcoord1, a_tangent
$output v_texcoord0, v_normal, v_color0, v_world, v_projected, v_texcoord1, v_tangent, v_ftLight, v_ftBasis

#include <bgfx_shader.sh>
uniform vec4 u_mirror;
uniform vec4 u_uvRows[4];
uniform vec4 u_layerOpts;
uniform vec4 u_passes;
uniform vec4 u_fog;
uniform vec4 u_height; // 起点、区间倒数、密度、密度图 V 轴符号（0 表示停用）
SAMPLER2D(s_fogRing, 15);
uniform vec4 u_surface;
uniform vec4 u_eye;
uniform vec4 u_lightDir;
uniform vec4 u_face;
uniform vec4 u_kind;
uniform vec4 u_prepass;
uniform vec4 u_stageMode;
uniform vec4 u_envKey;
uniform vec4 u_envDiffuse;
uniform vec4 u_keyLight;
uniform vec4 u_water;
uniform vec4 u_ftFloor;
#include "stage_irradiance.sh"

// skin_defaults、hair_defaults 和 sss_skins 都在顶点阶段计算面部补光。
// X 保存补光强度，Y 保存轮廓透光因子。两者使用法线纠正和凹凸贴图之前的方向。
vec2 ftVertexLight(vec3 n, vec3 toEye)
{
    float back = -dot(toEye,u_lightDir.xyz);
    float facing = saturate(mul(u_view,vec4(n,0.0)).z);
    float face = pow(facing,0.4)*(u_face.y+u_face.z*saturate(0.5+0.5*back));
    float rear = saturate(back);
    float fourth = rear*rear*rear*rear;
    float edge = saturate(1.0+dot(n,u_lightDir.xyz));
    // sss_skins_vs 在散射前使用较宽的四次方逆光瓣，头发和衣料仍用八次方。
    float spread = u_prepass.x>0.5 ? fourth : fourth*fourth;
    return vec2(face,(rear+spread)*edge*edge);
}

// 主通道、阴影与预通道共用此顶点布局。输出世界位置和两组 A3DA 变换后的 UV。
void main()
{
    vec4 pos = vec4(a_position, 1.0);
    v_world = mul(u_model[0], pos);
    // A3DA 可独立缩放三轴。用余子式和行列式符号求逆转置方向，片元阶段再归一化。
    vec3 a = mul(u_model[0],vec4(1.0,0.0,0.0,0.0)).xyz;
    vec3 b = mul(u_model[0],vec4(0.0,1.0,0.0,0.0)).xyz;
    vec3 c = mul(u_model[0],vec4(0.0,0.0,1.0,0.0)).xyz;
    float hand = sign(dot(cross(a,b),c));
    v_normal = (a_normal.x*cross(b,c) + a_normal.y*cross(c,a) + a_normal.z*cross(a,b))*hand;
    v_tangent = vec4(mul(u_model[0],vec4(a_tangent.xyz,0.0)).xyz,a_tangent.w*hand);
    v_ftBasis = vec3_splat(0.0);
    v_ftLight = vec2_splat(0.0);
    // FT 和 NPR1 共享面部补光及眼白基底。镜像仍使用原始法线。
    if (u_surface.x>0.5 && u_prepass.z<0.5)
    {
        vec3 ray = u_eye.xyz-v_world.xyz;
        vec3 toEye = ray*inversesqrt(max(dot(ray,ray),0.00000001));
        vec3 n = v_normal*inversesqrt(max(dot(v_normal,v_normal),0.00000001));
        v_ftLight = ftVertexLight(n,toEye);
        // 眼球主通道只需要眼白曲面法线，其余 FT 角色材质使用副切线。预通道没有眼球分支。
        if (u_prepass.x<0.5 && u_kind.y>0.5)
        {
            vec2 xy = (a_texcoord0-0.5)*vec2(-5.0,5.0);
            v_ftBasis = normalize(vec3(xy,sqrt(max(0.0,4.0-dot(xy,xy)))));
            v_normal = n;
        }
        else
        {
            // skin_defaults_vs 先构造副切线，再将背向法线修正到略微朝向相机的位置。
            v_tangent.xyz *= inversesqrt(max(dot(v_tangent.xyz,v_tangent.xyz),0.00000001));
            v_ftBasis = cross(n,v_tangent.xyz)*v_tangent.w;
            v_normal = n-toEye*(1.02*min(dot(toEye,n),0.0));
        }
    }
    else if (u_surface.x<0.5 && u_surface.w<0.5 && u_stageMode.x==3.0 &&
             u_prepass.x<0.5 && u_prepass.z<0.5)
    {
        // stage_blinn_vs 在顶点求菲涅耳五次幂，再对强度插值。
        // 复用角色光照的 X 分量。舞台镜像、散射预通道和其他材质不读取这个值。
        vec3 ray = u_eye.xyz-v_world.xyz;
        vec3 toEye = ray*inversesqrt(max(dot(ray,ray),0.00000001));
        v_normal *= inversesqrt(max(dot(v_normal,v_normal),0.00000001));
        float edge = saturate(1.0-dot(v_normal,toEye));
        v_ftLight.x = edge*edge*edge*edge*edge;
        if (u_ftFloor.y>0.5)
        {
            // 原版 STAGE 材质的切线也使用逆转置矩阵，手性由资源给出。
            vec3 t = (a_tangent.x*cross(b,c)+a_tangent.y*cross(c,a)+a_tangent.z*cross(a,b))*hand;
            v_tangent.xyz = t*inversesqrt(max(dot(t,t),0.00000001));
            v_ftBasis = cross(v_normal,v_tangent.xyz)*a_tangent.w;
        }
        else
        {
            // 未启用法线贴图时只在顶点求辐照度。直射光仍用片元归一化后的法线。
            v_ftBasis = stageIrradiance(v_normal);
        }
    }
    vec3 uv = vec3(a_texcoord0,1.0);
    vec3 uv2 = vec3(a_texcoord1,1.0);
    // glass_eye 和 glass_eye_nonsss 直接传递眼球、眼光两组坐标。
    // 预通道和镜像代理仍使用批次提供的变换。
    bool glassEye = u_surface.x>0.5 && u_kind.y>0.5 && u_prepass.x<0.5 && u_prepass.z<0.5;
    v_texcoord0 = glassEye ? uv.xy : vec2(dot(uv,u_uvRows[0].xyz),dot(uv,u_uvRows[1].xyz));
    v_texcoord1 = glassEye ? uv2.xy : vec2(dot(uv2,u_uvRows[2].xyz),dot(uv2,u_uvRows[3].xyz));
    v_color0 = u_layerOpts.z>0.5 ? clamp(a_color0,vec4_splat(0.0),vec4_splat(2.0)) : a_color0;
    // LAMBERT 和 blinn_per_vert 用世界矩阵的前三行直接变换法线。
    // 先乘顶点颜色再插值，保留缩放和辐照度的影响。无 IBL 时保留片元回退。
    // 镜像代理和角色分别以 -1 和 1 标记。代理没有主通道材质绑定，不能复用上一批的标志。
    if (u_surface.x<0.5 && u_surface.z<0.5 && u_surface.w<0.5 && u_stageMode.x<1.5 &&
        u_prepass.x<0.5 && u_prepass.z==0.0 && u_water.x<0.5 && u_envKey.w>0.5)
    {
        vec3 n = mul(u_model[0],vec4(a_normal.xyz,0.0)).xyz;
        vec3 key = saturate(dot(n,u_lightDir.xyz))*u_envDiffuse.rgb;
        v_color0.rgb *= stageIrradiance(n)*u_keyLight.rgb+key;
        v_ftLight.y = 1.0;
        if (u_stageMode.x>0.5)
        {
            // blinn_per_vert 的局部反射方向和镜面幂次同样在顶点求值。
            vec3 ray = u_eye.xyz-v_world.xyz;
            vec3 toEye = ray*inversesqrt(max(dot(ray,ray),0.00000001));
            vec3 h = toEye+u_lightDir.xyz;
            h *= inversesqrt(max(dot(h,h),0.00000001));
            v_ftLight.x = pow(saturate(dot(n,h)),u_ftFloor.w);
            v_ftBasis = reflect(-toEye,n);
        }
    }
    // 镜像平面用世界坐标表示。零平面使偏移为零，普通通道仍走同一套投影。
    vec3 offset = 2.0 * dot(v_world, u_mirror) * u_mirror.xyz;
    vec4 clip = mul(u_modelViewProj, pos) - mul(u_viewProj, vec4(offset, 0.0));
    gl_Position = clip;

    // 依照 stage_blinn.vert，在顶点阶段夹紧雾因子再插值。将反向深度还原为正向裁剪 Z，
    // 零到一深度范围用 W−2Z，负一到一范围用 −Z。这里不能除以 W。
    float z = mix(clip.w-2.0*clip.z,-clip.z,u_passes.w);
    float depth = saturate((z-u_fog.x)*u_fog.y)*u_fog.z;
    float height = saturate((-v_world.y-u_height.x)*u_height.y)*u_height.z;
    float fog = depth;
    if(abs(u_height.w)>0.5)
    {
        // stage_blinn / skin_defaults 以世界 XZ 查 16×16 区域。不同后端的离屏原点由 W 修正。
        vec2 uv = vec2(0.5+v_world.x*0.0625, 0.5-v_world.z*0.0625*u_height.w);
        float density = texture2DLod(s_fogRing,uv,0.0).r;
        float base = saturate(1.0+(v_world.y+u_height.x)*u_height.y);
        fog = u_height.z*(1.0-pow(base,1.0+3.0*density));
    }
    else if(u_height.z>0.0001)
        fog = u_surface.x>0.5 ? height : max(depth,height);
    // 屏幕采样只读 XY/W，空闲的 Z 分量传雾因子。实际深度仍由 gl_Position 决定。
    v_projected = vec4(clip.xy,fog,clip.w);
}
