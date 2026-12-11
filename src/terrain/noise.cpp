#include <vte/terrain/noise.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>

namespace vte::noise {
namespace {

// Perlin 2D 用的 8 个梯度方向。
// 只用 8 个方向 (而不是随机单位向量) 是 Perlin 2002 改进版的做法:
// 能避免"轴对齐偏好"——早期版本用随机梯度时, 网格轴向会看出条纹。
constexpr float kGradients[8][2] = {
    { 1.0f,  0.0f},
    {-1.0f,  0.0f},
    { 0.0f,  1.0f},
    { 0.0f, -1.0f},
    { 0.70710678f,  0.70710678f},
    {-0.70710678f,  0.70710678f},
    { 0.70710678f, -0.70710678f},
    {-0.70710678f, -0.70710678f},
};

/// 向下取整的整数转换。
/// 注意: 不能直接 static_cast<int>(x) —— 那是对 0 截断, 负数会出错
/// (x = -0.3 时 C++ 转换得 0, 但我们需要 -1, 否则格点计算错位)。
[[nodiscard]] constexpr int32_t FloorToInt(float x) noexcept {
    const int32_t i = static_cast<int32_t>(x);
    return (x < static_cast<float>(i)) ? i - 1 : i;
}

}  // namespace

// ---------------------------------------------------------------------------
// Perlin2D
// ---------------------------------------------------------------------------

Perlin2D::Perlin2D(uint32_t seed) {
    Reseed(seed);
}

void Perlin2D::Reseed(uint32_t seed) {
    // 用固定算法的 PRNG 保证跨平台/跨标准库结果一致。
    // std::mt19937 的输出序列是标准规定的, 所以同一 seed 在任何编译器上
    // 都得到同一张置换表 —— 这对"同一个种子生成同一地形"是必须的。
    std::vector<uint8_t> base(256);
    std::iota(base.begin(), base.end(), static_cast<uint8_t>(0));

    std::mt19937 rng(seed);
    std::shuffle(base.begin(), base.end(), rng);

    // 复制一份接在后面, 这样索引时可以直接 perm_[i] 而不用 perm_[i & 255]。
    perm_.resize(512);
    for (size_t i = 0; i < 512; ++i) {
        perm_[i] = base[i & 255];
    }
}

uint8_t Perlin2D::Hash(int32_t x, int32_t y) const noexcept {
    // 只取低 8 位, 与置换表大小一致。
    const int32_t xi = x & 255;
    const int32_t yi = y & 255;
    return perm_[perm_[xi] + yi];
}

float Perlin2D::Sample(Vec2 p) const noexcept {
    const int32_t x0 = FloorToInt(p.x);
    const int32_t y0 = FloorToInt(p.y);

    // 小数部分, 用于插值。
    const float xf = p.x - static_cast<float>(x0);
    const float yf = p.y - static_cast<float>(y0);

    const float u = QuinticFade(xf);
    const float v = QuinticFade(yf);

    // 四个格点各自取梯度向量, 与"格点到采样点"的位移做点积。
    const auto dot = [](uint8_t h, float dx, float dy) noexcept -> float {
        const float* g = kGradients[h & 7];
        return g[0] * dx + g[1] * dy;
    };

    const float n00 = dot(Hash(x0,     y0    ), xf,        yf       );
    const float n10 = dot(Hash(x0 + 1, y0    ), xf - 1.0f, yf       );
    const float n01 = dot(Hash(x0,     y0 + 1), xf,        yf - 1.0f);
    const float n11 = dot(Hash(x0 + 1, y0 + 1), xf - 1.0f, yf - 1.0f);

    // 先沿 x 插值两条边, 再沿 y 插值结果 (双线性 + fade 曲线)。
    const float nx0 = Lerp(n00, n10, u);
    const float nx1 = Lerp(n01, n11, u);
    return Lerp(nx0, nx1, v);
}

// ---------------------------------------------------------------------------
// fBm 家族
// ---------------------------------------------------------------------------

float Fbm(const Perlin2D& noise, Vec2 p, const FbmParams& params) noexcept {
    if (params.octaves <= 0) return 0.0f;

    float sum       = 0.0f;
    float freq      = params.frequency;
    float amp       = 1.0f;       // 相对振幅, 最后统一归一化
    float ampTotal  = 0.0f;

    for (int i = 0; i < params.octaves; ++i) {
        sum += noise.Sample(Vec2{p.x * freq, p.y * freq}) * amp;
        ampTotal += amp;
        freq *= params.lacunarity;
        amp  *= params.gain;
    }

    if (ampTotal <= 0.0f) return 0.0f;
    // 归一化到 [-1,1], 这样改 octaves 时整体高度不会突变。
    return (sum / ampTotal) * params.amplitude;
}

float Ridged(const Perlin2D& noise, Vec2 p, const FbmParams& params) noexcept {
    if (params.octaves <= 0) return 0.0f;

    float sum      = 0.0f;
    float freq     = params.frequency;
    float amp      = 1.0f;
    float ampTotal = 0.0f;
    float weight   = 1.0f;   // 上一层的结果, 用来调制本层的贡献

    for (int i = 0; i < params.octaves; ++i) {
        // 取绝对值再翻折: 噪声的零交叉变成尖峰 -> 山脊。
        float n = noise.Sample(Vec2{p.x * freq, p.y * freq});
        n = 1.0f - std::fabs(n);
        n *= n;              // 平方让脊线更锐利

        // multifractal 加权: 用上一层的值调制本层, 于是高处更陡、低处更平。
        n *= weight;
        weight = Saturate01(n * 2.0f);

        sum += n * amp;
        ampTotal += amp;
        freq *= params.lacunarity;
        amp  *= params.gain;
    }

    if (ampTotal <= 0.0f) return 0.0f;
    return Saturate01((sum / ampTotal) * params.amplitude);
}

float Billow(const Perlin2D& noise, Vec2 p, const FbmParams& params) noexcept {
    if (params.octaves <= 0) return 0.0f;

    float sum      = 0.0f;
    float freq     = params.frequency;
    float amp      = 1.0f;
    float ampTotal = 0.0f;

    for (int i = 0; i < params.octaves; ++i) {
        // 取绝对值: 负半轴翻上来, 形成圆润的丘包。
        const float n = std::fabs(noise.Sample(Vec2{p.x * freq, p.y * freq}));
        sum += n * amp;
        ampTotal += amp;
        freq *= params.lacunarity;
        amp  *= params.gain;
    }

    if (ampTotal <= 0.0f) return 0.0f;
    return Saturate01((sum / ampTotal) * params.amplitude);
}

}  // namespace vte::noise
