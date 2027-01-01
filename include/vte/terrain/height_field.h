// ============================================================================
//  高度场 —— 地形的"真值"来源
// ----------------------------------------------------------------------------
//  核心设计: 高度是一个 **纯函数** Height(worldX, worldZ) -> Y
//
//  为什么不预先生成到一个大数组里?
//    因为项目目标是"连续地形 + 实时生成 + 可分块加载"。
//    摄像机可以无限走下去, 不可能预生成整个世界。
//    所以任何一块地形都必须在需要时才求值, 而且求值结果只依赖坐标和种子 ——
//    这样相邻分块的接缝处才会自动吻合, 不需要任何"缝合"数据。
//
//  代价: 每次求值都要跑完整套 fBm。所以网格生成时应当
//    * 只在需要的位置求值 (而不是全图求值)
//    * 高层 LOD 用更少采样点
//  这也是四叉树 LOD 存在的意义之一。
// ============================================================================
#pragma once

#include <vte/terrain/noise.h>

#include <cstdint>

namespace vte::terrain {

struct Heightmap;   // terrain_presets.h: 以米为单位的高度图 (可选的高度来源)

/// 地形形状参数。
struct TerrainParams {
    uint32_t seed = 1337u;

    /// 基础频率。值越大, 山越"密"。典型 0.002 ~ 0.01 (单位是 1/米)。
    float baseFrequency = 0.0045f;

    /// fBm 叠加层数。4~8 比较合理。
    int octaves = 7;

    /// 每层频率倍数 / 振幅倍数。
    float lacunarity = 2.0f;
    float gain       = 0.5f;

    /// 垂直缩放: fBm 结果 (-1..1) 乘上它得到米。
    float amplitude = 220.0f;

    /// 海平面高度 (米)。低于它的部分可以渲染成水/滩涂。
    float seaLevel = 0.0f;

    /// 脊状噪声的混合比例 [0,1]。0 = 纯 fBm (平原丘陵), 1 = 纯脊状 (山脉)。
    float ridgeBlend = 0.45f;

    /// 蜿蜒/扭曲强度 (domain warp)。让山脊不那么笔直。
    /// 0 = 不扭曲。典型 20~80 米。
    float warpStrength = 45.0f;

    /// 扭曲采样用的低频噪声频率。
    float warpFrequency = 0.0015f;
};

/// 高度场。轻量可拷贝 —— 只持有一个 Perlin2D (512 字节的置换表)。
class HeightField {
public:
    explicit HeightField(const TerrainParams& params = {});

    /// 求任意世界坐标处的高度 (米)。纯函数, 无副作用, 线程安全
    /// (只要不并发调用 Reseed)。
    ///
    /// @param worldX 世界 X (米)
    /// @param worldZ 世界 Z (米)
    [[nodiscard]] float Height(float worldX, float worldZ) const noexcept;

    /// 用中心差分求法线 (未归一化的梯度)。
    /// 返回值为 (dY/dX, dY/dZ), 都是"每米高度变化"。
    /// 法线本身是 normalize(-dY/dX, 1, -dY/dZ)。
    void Gradient(float worldX, float worldZ, float sampleStep,
                  float& outDydx, float& outDydz) const noexcept;

    [[nodiscard]] const TerrainParams& Params() const noexcept { return params_; }

    /// 换一套参数 (会重建置换表)。
    void SetParams(const TerrainParams& params);

    /// 改用一张高度图作为高度来源 (双线性采样, 世界范围 [-W/2, W/2]²,
    /// W = cellSize*(width-1); 超出边界钳制)。传 nullptr 回到噪声模式。
    /// 高度图的生命周期由调用方负责。
    void SetHeightmap(const Heightmap* map) noexcept { heightmap_ = map; }
    [[nodiscard]] bool HasHeightmap() const noexcept { return heightmap_ != nullptr; }

private:
    TerrainParams   params_;
    noise::Perlin2D base_;   ///< 地形主体
    noise::Perlin2D warp_;   ///< domain warp 用的独立噪声
    const Heightmap* heightmap_ = nullptr;   ///< 非空时 Height() 从它双线性采样
};

}  // namespace vte::terrain
