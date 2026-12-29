// Future Tone's mirror source and the FLOOR pass share a reflection map.
// The source already carries the mirror light and material response.
#if defined(FT_MIRROR_PASS)
uniform vec4 u_mirrorDiffuse;
uniform vec4 u_mirrorAmbient;
uniform vec4 u_ftAmbient;

vec4 ftMirror(vec4 texel, vec3 vertexColor, vec3 normal)
{
    vec3 color = mix(u_albedo.rgb,texel.rgb,u_prepass.w);
    vec3 light;
    if(u_prepass.z>0.5)
    {
        // Mirrored performers use the authored reflector and character key.
        // A disabled reflector has zero RGB, leaving emissive details visible.
        if(texel.a<0.3) discard;
        float nl = dot(normal,u_lightDir.xyz);
        light = u_mirrorDiffuse.rgb*u_albedo.rgb*saturate(nl)
              + u_mirrorAmbient.rgb*(1.0+saturate(-nl)) + u_emission.rgb;
    }
    else
    {
        // Stage proxies are modelled upside down. Restore the vertical
        // normal for the irradiance polynomial without reflecting them twice.
        if(texel.a<=0.5) discard;
        vec3 indirect = stageLighting(normal*vec3(1.0,-1.0,1.0))*u_prepass.y;
        light = vertexColor*(indirect*u_keyLight.rgb*u_albedo.rgb+u_ftAmbient.rgb);
    }
    return vec4(color*light,texel.a);
}
#else
// Signed bump depth, normal map present, reflection UV scale, Blinn exponent.
uniform vec4 u_ftFloor;

vec3 ftFloor(vec3 texel, vec3 vertexColor, vec3 normal, vec3 viewDir,
             vec2 screen, vec2 uv, vec4 specMap, float visibilityFactor)
{
    // FLOOR uses the geometric normal for lighting. The bump map displaces
    // only the screen-space lookup, with its Y sign set by the framebuffer.
    vec3 material = mix(u_albedo.rgb,texel,u_stageMode.z);
    vec3 indirect = mix(u_fillLight.rgb,stageLighting(normal),u_envKey.w);
    float nl = saturate(dot(normal,u_lightDir.xyz));
    vec3 diffuse = material*vertexColor*u_albedo.rgb
                 * (indirect*u_keyLight.rgb+nl*u_envDiffuse.rgb);
    vec3 shadow = mix(u_shadowTint.rgb,vec3_splat(1.0),visibilityFactor);

    vec3 halfDir = unitVector(viewDir+u_lightDir.xyz);
    float nh = saturate(dot(normal,halfDir));
    float highlight = pow(nh,u_ftFloor.w);
    float edge = saturate(1.0-dot(normal,viewDir));
    float fresnel = edge*edge*edge*edge*edge*u_detail.y;
    vec3 direct = (0.18+fresnel)*highlight*u_envKey.rgb*u_specular.rgb*specMap.rgb;

    vec2 slope = normal.xz;
    if(u_ftFloor.y>0.5) slope = texture2D(s_normalMap,uv).xy*2.0-1.0;
    vec2 mirrorUV = (screen+slope*vec2(1.0,u_eye.w)*u_ftFloor.x)*u_ftFloor.z;
    vec3 mirror = texture2D(s_reflect,mirrorUV).rgb*u_passes.y;
    mirror *= (1.0+10.0*fresnel)*u_kind.w;

    // The gloss mask attenuates both highlights and reflections. Shadows
    // retain ambient diffuse but suppress the entire specular contribution.
    return diffuse*shadow+(direct+mirror)*(specMap.a*visibilityFactor);
}
#endif
