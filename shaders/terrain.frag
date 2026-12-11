#version 450

// ---------------------------------------------------------------------------
//  地形片元着色器
// ---------------------------------------------------------------------------
//  刻意与软件光栅器 (src/render/renderer.cpp 的 TerrainColor) 用同一套配色,
//  这样窗口里的画面和导出的 PPM 应该长得很像 —— 便于交叉验证两边都没错。
//
//  光照: 单个方向光的 Lambert。没有阴影/环境光遮蔽, 这里只求"能看清地形起伏"。
// ---------------------------------------------------------------------------

layout(location = 0) in vec3 inNormal;
layout(location = 1) in vec3 inWorldPos;
layout(location = 2) in vec2 inUV;

layout(location = 0) out vec4 outColor;

// 地形参数。用硬编码常量而不是 uniform: 这个 demo 只跑一套地形参数,
// 省掉一个 descriptor。要支持运行时调参再加 UBO 即可。
const float kAmplitude = 220.0;
const float kSeaLevel  = 0.0;
const vec3  kSunDir    = normalize(vec3(-0.45, 0.80, 0.40));
const float kAmbient   = 0.32;

vec3 terrainColor(float h, float slope) {
    float amp = max(1.0, kAmplitude);
    vec3 c;

    // 按高度分层: 滩涂 -> 低地森林 -> 草地 -> 裸岩 -> 雪
    if (h < kSeaLevel + amp * 0.02) {
        c = vec3(0.769, 0.729, 0.588);
    } else if (h < amp * 0.30) {
        c = vec3(0.290, 0.439, 0.243);
    } else if (h < amp * 0.55) {
        c = vec3(0.408, 0.502, 0.275);
    } else if (h < amp * 0.78) {
        c = vec3(0.478, 0.439, 0.376);
    } else {
        c = vec3(0.933, 0.941, 0.961);
    }

    // 坡度着色: 陡坡露出岩土色 (阈值约 70 度)
    if (slope > 0.32) {
        float t = clamp((slope - 0.32) / 0.30, 0.0, 1.0);
        c = mix(c, vec3(0.439, 0.392, 0.345), t);
    }
    return c;
}

void main() {
    vec3 n = normalize(inNormal);

    // 法线朝下说明是背面 (理论上剔除掉了, 这里兜底)
    if (n.y < 0.0) n.y = -n.y;

    float diffuse = max(dot(n, kSunDir), 0.0);
    float lit = kAmbient + (1.0 - kAmbient) * diffuse;

    float slope = 1.0 - n.y;
    vec3 base = terrainColor(inWorldPos.y, slope);

    outColor = vec4(base * lit, 1.0);
}
