#version 450

// ---------------------------------------------------------------------------
//  地形顶点着色器
// ---------------------------------------------------------------------------
//  输入: 位置 / 法线 / UV (与 terrain::Vertex 的内存布局一一对应, 8 个 float)
//  输出: 世界空间法线和世界坐标, 供片元着色器做光照和按高度配色。
//
//  MVP 用 push constant 传: 每帧只有 64 字节, 没必要为它建 uniform buffer
//  和 descriptor set —— 能省掉一整套描述符管理。
// ---------------------------------------------------------------------------

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;

layout(push_constant) uniform PushConstants {
    mat4 viewProj;
    // x=高度下限, y=高度上限, z=雪线(归一化高度 0..1; >=1.5 表示不下雪)
    // 配色按相对高度 scoped 到当前地形, 不再写死 220m。
    vec4 colorParams;
} pc;

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec3 outWorldPos;
layout(location = 2) out vec2 outUV;

void main() {
    gl_Position  = pc.viewProj * vec4(inPosition, 1.0);
    outNormal    = inNormal;
    outWorldPos  = inPosition;
    outUV        = inUV;
}
