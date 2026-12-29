// Input xy = view normal remapped to [0,1], z = material class, w = eye depth.
// 提取阶段 u_focus.zw 为反深度系数，叠墨阶段为两种材质的不透明度。
vec4 contourSample(vec2 uv)
{
    vec4 sampleValue = texture2DLod(s_aux,uv,0.0);
    // 眼深在数米外的半精度间隔可大于折痕阈值。优先读场景 D32F。
    if (u_focus.z > 0.0)
        sampleValue.w = u_focus.z / (texture2DLod(s_soft,uv,0.0).r + u_focus.w);
    else if (sampleValue.w <= 0.0)
        sampleValue.w = 6000.0;
    return sampleValue;
}

vec4 contourMask(vec2 uv)
{
    vec4 center = contourSample(uv);
    if (center.z <= 0.0 || center.x > 99.0) return vec4_splat(0.0);

    float skin = center.z > 0.5 ? 1.0 : 0.0;
    float strength = sqrt(saturate(u_focus.y/center.w+0.015625));
    vec2 pixel = abs(u_filter.xy);
    vec2 reference = vec2(1.0/1280.0,1.0/720.0);
    vec2 stride = mix(reference,pixel,saturate((center.w-2.0)/9.0))*u_focus.x;
    // 让点采样器选择实际像素。提前取整会在横向 1.5 像素时把两侧都扩大成 2。
    stride = max(pixel,stride);
    vec2 dx = vec2(stride.x,0.0);
    vec2 dy = vec2(0.0,-sign(u_filter.y)*stride.y);
    vec4 left = contourSample(uv-dx);
    vec4 right = contourSample(uv+dx);
    vec4 down = contourSample(uv-dy);
    vec4 up = contourSample(uv+dy);
    vec4 p = contourSample(uv-dx-dy);
    vec4 q = contourSample(uv+dx+dy);
    vec4 r = contourSample(uv-dx+dy);
    vec4 s = contourSample(uv+dx-dy);

    // R: depth crease. G: material boundary. B: normal crease. A: skin.
    float neighbors = left.z+right.z+up.z+down.z+p.z+q.z+r.z+s.z;
    float boundary = (skin > 0.0 ? neighbors < 7.5 : neighbors > 2.3) ? strength : 0.0;
    vec2 dz = 0.5*vec2(p.w+q.w,r.w+s.w)-center.w;
    // ContourCoef.x 随相机俯仰变化。皮肤的额外容差独立于镜头。
    float edge = max(dz.x,dz.y)-(4.0-3.0*strength)*(u_filter.w+0.0008*skin);
    if (edge > 0.0) return vec4(strength*saturate(300.0*edge+0.25),boundary,0.0,skin);
    if (min(dz.x,dz.y) < -0.003) return vec4(0.0,boundary,0.0,skin);

    float fold = 0.0;
    // 眼球保留皮肤类别和深度，但原始 YZ=0 解码为 XY=(-0.5,-0.5)。
    // 邻域含未写法线的像素时禁止计算折痕，深度和材质边界仍独立生效。
    vec3 axialMin = min(min(left.xyz,right.xyz),min(up.xyz,down.xyz));
    vec3 diagonalMin = min(min(p.xyz,q.xyz),min(r.xyz,s.xyz));
    vec3 valid = min(axialMin,diagonalMin);
    if (valid.z > 0.0 && min(valid.x,valid.y) >= 0.0)
    {
        float axial = saturate(2.0*(left.x-right.x))+0.5*saturate(2.0*(down.y-up.y));
        float slanted = saturate(1.414214*(p.x+p.y-q.x-q.y))+saturate(1.414214*(r.x+s.y-s.x-r.y));
        fold = 0.8*strength*saturate(1.2*max(axial,slanted)-0.6)*mix(1.0,0.2,skin);
    }
    float border = 0.0;
    if (strength > 0.9 && min(contourSample(uv-2.0*dx).z,contourSample(uv+2.0*dx).z)<=0.0)
        border = strength;
    return vec4(border,boundary,fold,skin);
}

// draw_npr_frame 只输出描边颜色和混合权重，原场景的 RGB 由硬件混合器读取。
// 没有轮廓的像素必须提前返回零权重，否则下方的非皮肤分支仍会加上 0.25。
vec4 contourInk(vec2 uv)
{
    vec4 mask = texture2DLod(s_aux,uv,0.0);
    if (mask.r+mask.g+mask.b <= 0.0) return vec4_splat(0.0);

    vec2 dx = vec2(1.0/1280.0,0.0);
    vec2 dy = vec2(0.0,1.0/720.0);
    vec4 p = texture2DLod(s_aux,uv-dx-dy,0.0);
    vec4 q = texture2DLod(s_aux,uv+dx+dy,0.0);
    vec4 r = texture2DLod(s_aux,uv-dx+dy,0.0);
    vec4 s = texture2DLod(s_aux,uv+dx-dy,0.0);
    if (mask.g > 0.0)
    {
        float h = max(texture2DLod(s_aux,uv-dx,0.0).r,texture2DLod(s_aux,uv+dx,0.0).r);
        float v = max(texture2DLod(s_aux,uv-dy,0.0).r,texture2DLod(s_aux,uv+dy,0.0).r);
        float diagonal = max(max(p.r,q.r),max(r.r,s.r));
        if (max(diagonal,max(h,v)) > 0.8*mask.g) mask.g = 0.0;
    }
    float skin = u_focus.z*max(mask.r,max(0.05*mask.g,mask.b*p.a*q.a*r.a*s.a));
    float other = u_focus.w*max(mask.b,0.7*max(mask.r,0.9*mask.g)+0.25);
    vec3 ink = mix(vec3(0.0,0.0,0.1583274),vec3(0.4,0.1,0.2),mask.a);
    float alpha = saturate(u_filter.w*mix(other,skin,mask.a));
    return vec4(ink,alpha);
}
