#include <vte/terrain/height_field.h>

#include <vte/terrain/terrain_presets.h>   // Heightmap (高度图模式)

#include <algorithm>
#include <cmath>

namespace vte::terrain {
namespace {

/// 两个 uint32 混合出一个派生种子。
/// 直接 base seed、base seed+1 会让两种噪声的相关性偏高, 混一下更安全。
[[nodiscard]] constexpr uint32_t DeriveSeed(uint32_t seed, uint32_t salt) noexcept {
    uint32_t h = seed ^ (salt + 0x9E3779B9u + (seed << 6) + (seed >> 2));
    // 一段简单的雪崩混合 (murmur3 finalizer 的变体)
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return h;
}

}  // namespace

HeightField::HeightField(const TerrainParams& params)
    : params_(params),
      base_(DeriveSeed(params.seed, 0u)),
      warp_(DeriveSeed(params.seed, 1u)) {}

void HeightField::SetParams(const TerrainParams& params) {
    params_ = params;
    base_.Reseed(DeriveSeed(params.seed, 0u));
    warp_.Reseed(DeriveSeed(params.seed, 1u));
}

float HeightField::Height(float worldX, float worldZ) const noexcept {
    // 高度图模式 (预设地形): 双线性采样, 高度图覆盖 [-W/2, W/2]^2 的世界。
    if (heightmap_ != nullptr) {
        const Heightmap& m = *heightmap_;
        if (m.width >= 2 && m.height >= 2 && m.cellSize > 0.0f) {
            const float halfX = m.cellSize * static_cast<float>(m.width - 1) * 0.5f;
            const float halfZ = m.cellSize * static_cast<float>(m.height - 1) * 0.5f;
            float fx = (worldX + halfX) / m.cellSize;
            float fz = (worldZ + halfZ) / m.cellSize;
            fx = std::clamp(fx, 0.0f, static_cast<float>(m.width - 1));
            fz = std::clamp(fz, 0.0f, static_cast<float>(m.height - 1));
            const int x0 = static_cast<int>(fx);
            const int z0 = static_cast<int>(fz);
            const int x1 = std::min(x0 + 1, m.width - 1);
            const int z1 = std::min(z0 + 1, m.height - 1);
            const float tx = fx - static_cast<float>(x0);
            const float tz = fz - static_cast<float>(z0);
            const float h00 = m.At(x0, z0), h10 = m.At(x1, z0);
            const float h01 = m.At(x0, z1), h11 = m.At(x1, z1);
            const float h0 = h00 + (h10 - h00) * tx;
            const float h1 = h01 + (h11 - h01) * tx;
            return h0 + (h1 - h0) * tz;
        }
    }

    // -----------------------------------------------------------------------
    // 1) Domain warp: 先把采样坐标本身用低频噪声推一下。
    //    不做这一步的话, 山脊会呈现明显笔直的"折线"感 —— 因为 Perlin 的
    //    等值线在格点附近趋于直线。推一下坐标后山脊自然弯曲。
    // -----------------------------------------------------------------------
    float sx = worldX;
    float sz = worldZ;

    if (params_.warpStrength > 0.0f) {
        const float wf = params_.warpFrequency;
        const float wx = warp_.Sample(noise::Vec2{worldX * wf, worldZ * wf});
        // 第二个分量错开一个偏移, 避免 X/Z 方向扭曲完全一致 (那样会变成斜向拉伸)
        const float wz = warp_.Sample(noise::Vec2{worldX * wf + 137.13f, worldZ * wf - 71.97f});
        sx += wx * params_.warpStrength;
        sz += wz * params_.warpStrength;
    }

    // -----------------------------------------------------------------------
    // 2) 主体: fBm 与 ridged 混合。
    // -----------------------------------------------------------------------
    noise::FbmParams fp;
    fp.octaves    = params_.octaves;
    fp.frequency  = params_.baseFrequency;
    fp.lacunarity = params_.lacunarity;
    fp.gain       = params_.gain;

    const noise::Vec2 p{sx, sz};

    float h;
    if (params_.ridgeBlend <= 0.0f) {
        h = noise::Fbm(base_, p, fp);                       // [-1,1]
        h = (h + 1.0f) * 0.5f;                              // -> [0,1]
    } else if (params_.ridgeBlend >= 1.0f) {
        h = noise::Ridged(base_, p, fp);                    // [0,1]
    } else {
        const float plains = (noise::Fbm(base_, p, fp) + 1.0f) * 0.5f;  // [0,1]
        const float ridges = noise::Ridged(base_, p, fp);               // [0,1]
        h = noise::Lerp(plains, ridges, params_.ridgeBlend);
    }

    // h 现在在 [0,1]。乘上振幅并减去海平面偏移, 让海平面落在 0 附近。
    return h * params_.amplitude;
}

void HeightField::Gradient(float worldX, float worldZ, float sampleStep,
                           float& outDydx, float& outDydz) const noexcept {
    // 中心差分。比前向差分精度高一阶, 且对法线的对称性更好。
    // sampleStep 太小会放大浮点噪声, 太大则丢失细节; 一般取网格间距的量级。
    const float step = (sampleStep > 0.0f) ? sampleStep : 1.0f;
    const float inv2s = 1.0f / (2.0f * step);

    const float hxp = Height(worldX + step, worldZ);
    const float hxm = Height(worldX - step, worldZ);
    const float hzp = Height(worldX, worldZ + step);
    const float hzm = Height(worldX, worldZ - step);

    outDydx = (hxp - hxm) * inv2s;
    outDydz = (hzp - hzm) * inv2s;
}

}  // namespace vte::terrain
