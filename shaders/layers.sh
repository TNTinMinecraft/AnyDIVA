// The second channel is shared by the light map, the opacity mask and
// (on HAIR) the transmission map. A captured frame uses bottom-left UVs.
SAMPLER2D(s_texColor, 0);
SAMPLER2D(s_second, 6);
SAMPLER2D(s_opacity, 7);
uniform vec4 u_material; // cutout, ignore source alpha, material opacity, saturate before inverse blend
uniform vec4 u_layers;   // combine (-1 transmission, 0 single), opacity, clip V scale, secondary V scale
uniform vec4 u_layerOpts; // opacity V flip, FT silhouette, stage colour clamp, tights

float layerMask(vec2 uv2)
{
    return texture2D(s_opacity,vec2(uv2.x,mix(uv2.y,1.0-uv2.y,u_layerOpts.x))).a;
}

vec4 layered(vec2 uv, vec2 uv2, vec4 tint)
{
    vec4 src=texture2D(s_texColor, vec2(uv.x, mix(uv.y,1.0-uv.y,u_layers.z)));
    // tightsas 和 tights_npr1_nonsssas 都用主图 alpha 与 UV2 遮罩控制厚度。
    // 原程序不按这两项裁剪网格，透明度仍受角色淡出和材质控制。
    bool tights=u_layerOpts.w>0.5;
    if(u_material.y>0.5) src.a=1.0;
    if(u_layers.x>0.5)
    {
        vec4 b=texture2D(s_second, vec2(uv2.x, mix(uv2.y,1.0-uv2.y,u_layers.w)));
        if(u_layers.x<1.5) src.rgb=mix(src.rgb,b.rgb,b.a);
        else if(u_layers.x<2.5) src*=b;
        else if(u_layers.x<3.5) src=vec4(src.rgb+b.rgb,src.a*b.a);
        else src.rgb*=b.rgb/(0.004+b.a);
    }
    if(tights) src.a=1.0;
    else if(u_layers.y>0.5) src.a=layerMask(uv2);
    src.a*=tint.a*u_material.z;
    if(src.a<u_material.x) discard;
    return src;
}
