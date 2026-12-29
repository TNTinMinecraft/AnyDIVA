// 原版 0xCCD2C0 在写入角色背光常量 cb1[28] 前使用的单精度倍率。
#define CHARA_LUCE_SCALE 3.414213419

SAMPLERCUBE(s_irradiance, 8);
#include "stage_irradiance.sh"
uniform vec4 u_probeRows[3];

vec3 probeVector(vec3 n)
{
    return vec3(dot(n,u_probeRows[0].xyz),dot(n,u_probeRows[1].xyz),dot(n,u_probeRows[2].xyz));
}

vec3 stageLighting(vec3 normal)
{
    return max(vec3_splat(0.0),stageIrradiance(normal));
}
