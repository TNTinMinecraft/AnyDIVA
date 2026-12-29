// 原版头发和衣料分别调整红差、亮度、蓝差，再按同一矩阵恢复底色。
vec3 mmCrYCb(vec3 c)
{
    return vec3(dot(c,vec3(0.5,-0.41834259,-0.08165740)),
                dot(c,vec3(0.2989,0.5866,0.1145)),
                dot(c,vec3(-0.16877469,-0.33122531,0.5)));
}

// 只截断材质底色。补光与高光在此后相加，允许输出超过 1 的 HDR 颜色。
vec3 mmRgb(vec3 c)
{
    return saturate(vec3(c.y+1.4022*c.x,c.y-0.714486*c.x-0.345686*c.z,c.y+1.771*c.z));
}

// 发丝按纹理低频颜色与朝向分成明暗两档。覆盖率由调用者根据当前阴影通道提供。
vec3 mmHairColor(vec3 ycc,vec3 n,float coverage)
{
    float red=saturate(25.0*ycc.x-0.5)*saturate(1.5-25.0*ycc.z);
    vec3 warmth=vec3(0.10,0.05,0.05)+vec3(0.05,-0.05,0.03)*saturate(10.0*ycc.z+1.5);
    vec3 dark=mmRgb(ycc*vec3(0.8,0.4,0.8));
    vec3 bright=mmRgb(ycc*vec3(1.3,1.0,1.3));
    float ramp=pow(saturate(dot(n,vec3(0.498273,0.830455,0.249136))),0.3);
    return mix(dark,bright,coverage*ramp)+red*warmth;
}

// 有切线、纵向和径向三种发束。菜单和舞台共用同一套方向规则。
vec3 mmStrandAxis(vec2 uv,vec3 original,vec3 tangent,vec3 bitangent,float bump,float anisotropy)
{
    vec3 axis=bitangent;
    if(bump>0.0 && anisotropy<1.5) axis=tangent;
    if(bump>0.0 && anisotropy>2.5)
    {
        vec2 radial=2.0*uv-1.0;
        vec3 dir=tangent*radial.x+bitangent*radial.y+0.01*original;
        axis=dir.xzz;
    }
    return axis;
}

// 服装向光色使用非线性亮度和色差。
vec3 mmClothBright(vec3 c)
{
    vec2 saturated=0.5*sign(c.xz)*pow(abs(2.0*c.xz),vec2_splat(0.85));
    return mmRgb(vec3(saturated.x,1.0-0.97*pow(abs(1.0-c.y),1.5),saturated.y));
}
