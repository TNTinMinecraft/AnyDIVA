$input v_texcoord0
#include <bgfx_shader.sh>
SAMPLER2D(s_source, 0);
SAMPLER2D(s_aux, 1);
uniform vec4 u_probeRect[6];
uniform vec4 u_probeInfo[6];
uniform vec4 u_filter; // 1/w, 1/h, sample D32F, reuse prior probes

// 仅有 6 个片元。以像素中心复现 7 mm 方片的 GREATER_EQUAL 深度测试。
// 一旦任意样本通过即可结束。MSAA 的 D32F 无法采样，改用已解析的眼深。
float visibleSample(vec4 rect, vec4 info)
{
    for (float y = rect.y; y < rect.w; y += 1.0)
    {
        for (float x = rect.x; x < rect.z; x += 1.0)
        {
            vec2 uv = (vec2(x,y) + 0.5) * u_filter.xy;
            vec4 d = texture2DLod(s_source,uv,0.0);
            bool passDepth = u_filter.z > 0.5 ? info.x >= d.r
                                             : (d.a <= 0.0 || info.y <= d.a);
            if (passDepth) return 1.0;
        }
    }
    return 0.0;
}

void main()
{
    int slot = int(min(5.0, floor(v_texcoord0.x * 6.0)));
    vec4 info = u_probeInfo[slot];
    // R、G、A 分别保存最近三次派发的结果。冷启动未提交过的格为零。
    // 49C172 先转读槽，49CE17 写读槽之后两格。演员缺席只转槽，保留旧查询。
    vec3 prev = texture2D(s_aux,v_texcoord0).rga * u_filter.w;
    float current = prev.z;
    if (info.z > 0.5)
        current = visibleSample(u_probeRect[slot],info);
    // B 是本拍的写入许可。零权重豁免本拍判断，仍须提交方片供两拍后读取。
    float permit = info.z > 0.5 && info.w > 0.0 ? prev.y : 1.0;
    gl_FragColor = vec4(current,prev.x,permit,prev.y);
}
