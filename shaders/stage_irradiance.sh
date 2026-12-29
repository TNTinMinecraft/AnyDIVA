// 原版舞台光照将世界法线扩展为四分量，分别计算 RGB 的辐照度二次型。
// 舞台顶点与 STAGE 像素程序保留有符号值。需要非负亮度的通道在调用处截断。
uniform vec4 u_irradiance[12];

vec3 stageIrradiance(vec3 normal)
{
    vec4 n = vec4(normal,1.0);
    vec4 r = vec4(dot(u_irradiance[0],n),dot(u_irradiance[1],n),
                  dot(u_irradiance[2],n),dot(u_irradiance[3],n));
    vec4 g = vec4(dot(u_irradiance[4],n),dot(u_irradiance[5],n),
                  dot(u_irradiance[6],n),dot(u_irradiance[7],n));
    vec4 b = vec4(dot(u_irradiance[8],n),dot(u_irradiance[9],n),
                  dot(u_irradiance[10],n),dot(u_irradiance[11],n));
    return vec3(dot(r,n),dot(g,n),dot(b,n));
}
