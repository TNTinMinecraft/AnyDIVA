// FT stage materials. u_ftFloor.yw also carries normal map presence and the
// Blinn exponent for ordinary stage draws. Keep the authored HDR light values.
// STAGE 使用 vertexLight.x 传菲涅耳项，无法线图时 vertexBasis 为顶点辐照度。
// 简化 Blinn 用同一组插值量传递高光幂次和反射方向，vertexLight.y 标记顶点已乘光照。
vec3 ftStage(vec3 texel, vec4 vertexColor, vec3 geomN, vec3 tangentDir,
             vec3 bitangentDir, vec3 viewDir, vec2 uv, vec4 specMap, float vis,
             vec2 vertexLight, vec3 vertexBasis)
{
    vec4 tint = vertexColor;
    vec3 material = mix(u_albedo.rgb,texel,u_stageMode.z);
    // sky_default uses the colour directly, unlike emissive CONSTANT.
    if(u_stageMode.x>3.5) return material*tint.rgb;
    if(u_surface.w>0.5)
        return material*tint.rgb*u_albedo.rgb*u_emission.rgb;

    vec3 shadow = mix(u_shadowTint.rgb,vec3_splat(1.0),vis);
    vec3 n = geomN;
    vec3 halfDir = unitVector(viewDir+u_lightDir.xyz);
    vec3 spec = u_specular.rgb*specMap.rgb;
    if(u_stageMode.x>2.5)
    {
        // 菲涅耳项来自几何顶点。扰动后的法线只用于辐照度、直射和局部反射。
        if(u_ftFloor.y>0.5)
        {
            vec2 slope = texture2D(s_normalMap,uv).xy*2.0-1.0;
            slope = 1.5*slope+vec2_splat(2.0*slope.y*slope.y*slope.y);
            n = unitVector(geomN+tangentDir*slope.x+bitangentDir*slope.y);
        }
        vec3 indirect = u_ftFloor.y>0.5 ? stageIrradiance(n) : vertexBasis;
        indirect = mix(u_fillLight.rgb,indirect,u_envKey.w);
        vec3 key = saturate(dot(n,u_lightDir.xyz))*u_envDiffuse.rgb;
        vec3 diffuse = (indirect+key)*tint.rgb*u_keyLight.rgb+u_emission.rgb;
        float fresnel = vertexLight.x*u_detail.y;
        float spot = pow(saturate(dot(n,halfDir)),u_ftFloor.w);
        vec3 shine = spot*u_envKey.rgb*u_lampSpec.rgb*(0.18+fresnel)*spec;
        float mask = (1.0+10.0*fresnel)*u_kind.w*specMap.a;
        if(u_stageMode.w>0.5 && mask>0.01)
            shine += textureCube(s_envmap,reflect(-viewDir,n)).rgb*mask;
        return 0.96*material*diffuse*shadow+vis*shine;
    }

    vec3 diffuse;
    if(u_stageMode.x<1.5)
    {
        // 颜色中的顶点光照已经插值。没有可用探针时沿用环境色回退。
        diffuse = tint.rgb*shadow;
        if (vertexLight.y<0.5)
        {
            vec3 indirect = mix(u_fillLight.rgb,stageLighting(n),u_envKey.w);
            vec3 key = saturate(dot(n,u_lightDir.xyz))*u_envDiffuse.rgb;
            diffuse *= indirect*u_keyLight.rgb+key;
        }
        if(u_stageMode.x<0.5) return material*diffuse;
    }
    else
    {
        // blinn_per_frag encodes normal orientation in vertex alpha. Its
        // additive vertex colour is outside the shadowed cubemap term.
        if(u_ftFloor.y>0.5)
        {
            vec2 slope = texture2D(s_normalMap,uv).xy*2.0-1.0;
            n = 0.8*geomN+tangentDir*slope.x+bitangentDir*slope.y;
        }
        n *= 2.0*tint.a-1.0;
        vec3 indirect = mix(u_fillLight.rgb,textureCubeLod(s_irradiance,n,0.0).rgb,u_envKey.w);
        diffuse = indirect*u_keyLight.rgb*shadow+0.5*tint.rgb;
    }

    vec3 r = vertexLight.y>0.5 ? vertexBasis : reflect(-viewDir,n);
    vec3 shine = vec3_splat(0.0);
    if(u_stageMode.w>0.5)
        shine = textureCube(s_envmap,r).rgb*u_kind.w*u_lampSpec.rgb;
    else if(u_stageMode.x<1.5 && u_stageMode.y>0.5)
    {
        float highlight = vertexLight.y>0.5 ? vertexLight.x : pow(saturate(dot(n,halfDir)),u_ftFloor.w);
        shine = highlight*u_envKey.rgb;
    }
    else if(u_envKey.w>0.5)
    {
        float gloss = (u_ftFloor.w-16.0)/112.0;
        shine = mix(textureCube(s_gloss1,r).rgb,textureCube(s_gloss0,r).rgb,1.0-gloss)
              * u_lampSpec.rgb;
    }
    return material*diffuse+vis*shine*spec;
}
