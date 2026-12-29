SAMPLER2D(s_videoY, 7);
SAMPLER2D(s_videoU, 8);
SAMPLER2D(s_videoV, 9);
uniform vec4 u_chroma;
uniform vec4 u_lumaRange;

// Use the colour matrix and video range signalled by the decoded VP9 frame.
vec3 readVideo(vec2 uv)
{
    float y=(texture2D(s_videoY,uv).r-u_lumaRange.x)*u_lumaRange.y;
    vec2 c=vec2(texture2D(s_videoU,uv).r,texture2D(s_videoV,uv).r)-128.0/255.0;
    return saturate(y+vec3(u_chroma.x*c.y,dot(u_chroma.yz,c),u_chroma.w*c.x));
}
