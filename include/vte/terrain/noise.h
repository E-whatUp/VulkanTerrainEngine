// ============================================================================
//  程序化噪声
// ----------------------------------------------------------------------------
//  设计要点:
//    * 无外部依赖, 不引入 GLM / Vulkan — 方便以后给 node-addon-api 绑定。
//    * 同一个 seed 永远得到同一张地形 (确定性), 否则地形分块加载时会接不上缝。
//    * 不是"随机生成一张纹理", 而是"给定坐标求值"的纯函数 —— 这点很关键:
//      连续/无限地形不能把高度预先生成到数组里, 必须能按需查询任意坐标,
//      包括摄像机走到很远的地方时。
//    * fBm 只做"大气"叠加, 不做水力侵蚀 (侵蚀开销大且需要整块地形参与)。
// ============================================================================
#pragma once

#include <cstdint>
#include <vector>

namespace vte::noise {

/// 2 分量 vec2。刻意不用 GLM —— 核心库要能脱离图形栈独立编译。
struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

// ---------------------------------------------------------------------------
// Perlin 2D 梯度噪声
// ---------------------------------------------------------------------------
/// 经典 Perlin 噪声 (Ken Perlin, 1985 / 2002 改进版)。
///
/// 特点: 在整数格点处值恒为 0, 因此视觉上比 value noise 自然, 但"山地"
/// 感偏弱 —— 通常配合 fBm 多八度叠加使用。
///
/// 返回值域: 约 [-1, 1] (理论上界是 ±sqrt(2)/2 ≈ ±0.707, 实测峰峰值接近 1)。
class Perlin2D {
public:
    explicit Perlin2D(uint32_t seed = 0);

    /// 单八度采样。
    /// @param p 世界坐标 (任意实数, 内部按整数格点取梯度)
    /// @return 约 [-1, 1]
    [[nodiscard]] float Sample(Vec2 p) const noexcept;

    /// 重新播种 (会重建置换表)。
    void Reseed(uint32_t seed);

private:
    // 512 = 256 个 0..255 的置换 + 一份复制, 用来省掉索引时的 & 255。
    // 这是 Perlin 原版技巧, 目的是避免在热循环里做取模。
    std::vector<uint8_t> perm_;  // 大小 512

    [[nodiscard]] uint8_t Hash(int32_t x, int32_t y) const noexcept;
};

// ---------------------------------------------------------------------------
// 分形叠加 (fBm)
// ---------------------------------------------------------------------------
/// 分形布朗运动参数。
///
/// "分形"的含义: 每一个八度 (octave) 频率翻倍、振幅按 gain 衰减,
/// 于是叠加出既有大山又有小碎石的层次感。单个八度看起来太"平滑"。
struct FbmParams {
    int   octaves     = 6;      ///< 叠加层数。越多越细腻, 也越慢。地形常用 4~8。
    float frequency   = 1.0f;   ///< 基础频率 (世界坐标 -> 噪声坐标的缩放)
    float amplitude   = 1.0f;   ///< 总振幅
    float lacunarity  = 2.0f;   ///< 每层频率倍数。经典值 2.0。想要更"碎"可用 2.5。
    float gain        = 0.5f;   ///< 每层振幅倍数。经典值 0.5。
                                ///   gain 越大越粗糙 (高频占比高), 越小越平滑。
};

/// 标准 fBm: 各八度直接相加。
/// 返回值域约 [-1, 1] (已按总振幅归一化)。
[[nodiscard]] float Fbm(const Perlin2D& noise, Vec2 p, const FbmParams& params) noexcept;

/// 脊状 fBm (ridged multifractal)。
///
/// 做法: 每层取 1 - |noise|, 于是噪声的"零交叉"变成山脊, 适合做山脉。
/// 再乘上一层的结果做加权 (multifractal), 让高处更陡、低处更平。
///
/// 返回值域 [0, 1]。
[[nodiscard]] float Ridged(const Perlin2D& noise, Vec2 p, const FbmParams& params) noexcept;

/// 起伏状 fBm: 每层取 |noise|, 形成"圆丘"感, 适合丘陵。
/// 返回值域 [0, 1]。
[[nodiscard]] float Billow(const Perlin2D& noise, Vec2 p, const FbmParams& params) noexcept;

// ---------------------------------------------------------------------------
// 工具
// ---------------------------------------------------------------------------
/// 5 次平滑插值曲线 6t^5 - 15t^4 + 10t^3。
/// 相比 3 次的 smoothstep, 它能保证二阶导连续 ——
/// 这直接影响法线贴图的连续性: 用 3 次曲线会在格点处看出"方格"。
[[nodiscard]] constexpr float QuinticFade(float t) noexcept {
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

/// 把 x 线性映射到 [0,1] 并截断。
[[nodiscard]] constexpr float Saturate01(float x) noexcept {
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

/// 线性插值。
[[nodiscard]] constexpr float Lerp(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

}  // namespace vte::noise
