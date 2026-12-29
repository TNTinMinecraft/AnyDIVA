SAMPLER2D(s_texColor, 0);
// x = alpha threshold, y = ignore texture alpha, z = RGB gamma exponent.
// w is the display gain for signed wave maps in the ImGui inspector.
// Set all components to zero for unmodified UI and video samples.
uniform vec4 u_material;

vec4 sampleMaterial(vec2 uv, vec4 tint)
{
    vec4 texel = texture2D(s_texColor, uv);
    if (u_material.w > 0.0)
        texel.rgb = saturate((texel.rgb-128.0/255.0)*u_material.w+0.5);
    if (u_material.y > 0.5)
        texel.a = 1.0;
    if (u_material.z > 0.0)
        texel.rgb = pow(texel.rgb, vec3(u_material.z, u_material.z, u_material.z));
    vec4 color = texel * tint;
    if (color.a < u_material.x)
        discard;
    return color;
}
