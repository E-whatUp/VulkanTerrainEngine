// ============================================================================
//  四叉树 LOD
// ----------------------------------------------------------------------------
//  要解决的问题: 连续地形不可能一次全部生成。近处要密网格, 远处可以很粗。
//
//  ========================  LOD 判据  ========================
//  用屏幕空间误差 (screen-space error), 而不是"距离阈值":
//
//      screenError(像素) = geometricError(米) * projectionScale / distance(米)
//      projectionScale   = 屏幕半高 / tan(半fov)
//
//  来自透视投影的相似三角形关系。好处是阈值有明确的物理含义 ——
//  "该块用当前 LOD 渲染时误差不超过 2 个像素", 而且自动适配分辨率变化。
//
//  ====================  几何误差怎么算  ====================
//  这是本文件最关键的部分, 也是最容易写错的地方。
//
//  ❌ 错误做法 1: 用"块内高度起伏"(max|H - mean|)当误差
//     问题: 块越小, 固定采样网格越能捕捉细节, 误差反而越大 ——
//     导致细分永远停不下来, 一路细分到 maxDepth。
//     (本实现第一版就踩了这个坑: 20000 个块全是 LOD 11~12。)
//
//  ❌ 错误做法 2: 误差与块大小成正比 (error = chunkSize * C)
//     问题: 完全不看地形内容。平坦平原和陡峭山区得到同样的细分,
//     自适应能力丧失。
//
//  ✅ 正确做法: 直接度量"用这个 LOD 的网格近似真实地形, 会错多少米"
//     给定块的 LOD 级别 L (0 = 最粗), 设该级别网格的采样间距为 s(L),
//     则把真实地形 H 与"在 L(L) 随机取样的双线性重建 H̃_L"比较:
//
//         geometricError(L) = max | H(p) - H̃_L(p) |   , p 遍历块内
//
//     这就是 mipmap 的"细节损失"含义: 采样越粗, 丢失的高频越多, 误差越大。
//     地形平坦处 H̃_L ≈ H 误差就小, 于是自动停止细分;
//     山区则继续细分。**自适应能力来自这里。**
//
//  由此推出一个必要结论: LOD 级别必须是**网格分辨率**, 不能等同于树深度。
//  树深度决定块有多大 (几何尺度), LOD 决定块内采多密 —— 两者是正交的。
//  本实现用一条"分辨率基准线"把它们连起来:
//
//      lod(L) = max(0, log2( cellSize(L) / fineCellSize ))
//      cellSize(L) = worldSize / 2^L        <- 深度 L 的块里, 每格多少米
//
//  其中 fineCellSize 是"每格多少米就不再细分了"(即最细 LOD 的格宽)。
//  这样: 大块 -> 格粗 -> LOD 小; 小块 -> 格细 -> LOD 大。符合直觉。
//
//  ========================  视锥剔除  ========================
//  轴对齐 AABB 对 6 个平面测试。剔除发生在细分判断之前, 所以视野外的块
//  连误差都不用算 —— 这是性能上最重要的优化。
// ============================================================================
#pragma once

#include <vte/terrain/height_field.h>

#include <cstdint>
#include <vector>

namespace vte::terrain {

/// 轴对齐正方形块 (世界坐标 XZ 平面上的范围)。
struct ChunkBounds {
    float minX = 0.0f;
    float minZ = 0.0f;
    float maxX = 0.0f;
    float maxZ = 0.0f;

    [[nodiscard]] float Size()    const noexcept { return maxX - minX; }
    [[nodiscard]] float CenterX() const noexcept { return (minX + maxX) * 0.5f; }
    [[nodiscard]] float CenterZ() const noexcept { return (minZ + maxZ) * 0.5f; }

    [[nodiscard]] bool ContainsXZ(float x, float z) const noexcept {
        return x >= minX && x <= maxX && z >= minZ && z <= maxZ;
    }
};

/// 一个被选中要渲染的块。
struct ChunkLodInfo {
    ChunkBounds bounds;
    int         lod      = 0;     ///< 0 = 最粗。数值越大采样越密。
    uint32_t    depth    = 0;     ///< 四叉树深度 (根为 0)
    float       error    = 0.0f;  ///< 估算的几何误差 (米) —— 最终选中的 LOD 的误差
    float       distance = 0.0f;  ///< 到摄像机的最近水平距离 (米)
};

/// 摄像机/投影参数。算屏幕空间误差只需要这些。
struct CameraParams {
    float posX = 0.0f;
    float posY = 0.0f;
    float posZ = 0.0f;

    /// yaw = 0 看向 +Z, 逆时针为正。pitch 正值为向上看。
    float yaw   = 0.0f;
    float pitch = 0.0f;

    float verticalFovRadians = 1.0471976f;  ///< 60°
    float nearPlane          = 0.1f;
    float farPlane           = 20000.0f;

    int screenHeightPixels = 1080;
};

/// 四叉树 LOD 配置。
struct QuadtreeConfig {
    /// 覆盖范围 (正方形世界区域)。
    /// 目前地形是有界的; 无限地形以后要改成按摄像机位置滚动重根。
    float worldMinX = -4096.0f;
    float worldMinZ = -4096.0f;
    float worldSize = 8192.0f;

    /// 四叉树最大深度。深度 d 的块边长 = worldSize / 2^d。
    ///
    /// 这个值直接决定块数, 是**性能上最敏感的旋钮**: 每加 1, 最细层块的
    /// 面积变成 1/4, 块数大约变成 4 倍。
    /// 实测 (8192m 世界, maxLod=4, maxCellPixels=2, 1080p, 视野 4000m):
    ///   maxDepth=8  ->   756 块
    ///   maxDepth=10 ->  4617 块       <-- 默认值
    ///   maxDepth=12 -> 25103 块 (偏多)
    uint32_t maxDepth = 10;

    /// 块内网格的最大 LOD 档位。lod 决定采样点数: n = 2 << lod 个点/边。
    ///   maxLod=4 -> 32x32 点 -> 31x31 个四边形 (约等于 QuadMeshConfig 的 16)
    /// 每提升 1 档, 顶点数大致翻 4 倍。
    int maxLod = 4;

    /// 细分阈值 —— 以**屏幕像素**为单位的格宽上限。
    /// 含义: "地形的每个网格格子, 投到屏幕上不要超过这么多像素"。
    /// 这是地形 LOD 最实用的判据: 直接控制视觉密度, 与分辨率/fov 自动适配。
    ///   调小 = 更密的网格、更多块; 调大 = 更省、更块状。
    ///   1~4 是常用范围 (2 约等于"格子在屏幕上占 2 像素")。
    float maxCellPixels = 2.0f;

    /// 细分阈值 (像素) —— 基于**几何误差**的辅助判据, 默认关闭。
    ///
    /// 设为 >0 时, 还会要求"该级别网格的几何误差投影到屏幕后不超过这个值"。
    ///
    /// 为什么默认关闭: `maxCellPixels` 本身已经隐含了误差上限 ——
    /// 格子越小, 双线性重建误差越小; 把格子压到固定像素尺寸后, 误差自动
    /// 被限制在同一个量级。再加一道误差判据, 两者会在不同尺度上互相打架
    /// (误差阈值按像素算, 而块越远允许的米级误差越大, 反而比格宽判据更严),
    /// 实测会让细分次数显著上升却换不到可见的画质提升。
    ///
    /// 保留它是为了以后做真正的**内容自适应**: 平坦区域误差≈0, 可以比
    /// 格宽判据更早停止细分, 从而省下顶点。要启用请配合调大 maxDepth。
    float screenErrorThresholdPixels = 0.0f;

    /// 是否启用视锥剔除。
    /// 【诊断用】视锥平面公式此前有误 (选中的块 94% 在相机背后), 已修正;
    /// 但边界情况仍在核对中, 置 false 可绕过视锥、仅按距离筛选, 用于出图验证。
    bool frustumCulling = true;

    /// 最远渲染距离 (米)。超过直接不生成。
    float maxRenderDistance = 4000.0f;

    /// 视锥剔除用的地形高度上下界 (保守即可, 宁大勿小)。
    float minHeight = -500.0f;
    float maxHeight =  500.0f;

    /// 单次选择最多返回多少块 —— 防止参数设错时爆内存。
    size_t maxChunks = 20000;
};

/// 选择结果。
struct LodSelection {
    std::vector<ChunkLodInfo> chunks;

    // 统计 (调参和测试用)
    size_t quadtreeNodesVisited = 0;
    size_t culledByFrustum      = 0;
    size_t culledByDistance     = 0;
    size_t culledByBudget       = 0;
    size_t subdividedByCell     = 0;  ///< 因格宽判据不够细而细分的次数
    size_t subdividedByError    = 0;  ///< 因几何误差判据不够细而细分的次数

    /// 各 LOD 级别选中的块数, 下标即 lod。用于观察 LOD 分布是否合理。
    std::vector<size_t> chunksPerLod;
};

/// 四叉树 LOD 选择器。
class QuadtreeLod {
public:
    QuadtreeLod(const HeightField& heightField, const QuadtreeConfig& config);

    [[nodiscard]] LodSelection Select(const CameraParams& camera) const;

    [[nodiscard]] const QuadtreeConfig& Config() const noexcept { return config_; }
    [[nodiscard]] const HeightField&    Field()  const noexcept { return field_; }

    /// 该深度下块内使用的 LOD 档位。
    ///
    /// 规则: LOD 随深度**线性**提升, 最深层用 maxLod, 每浅一层降一档。
    ///   lod(depth) = max(0, maxLod - (maxDepth - depth))
    ///
    /// 这是整个层级结构能收敛的关键:
    ///   细分让块变小, 同时让块内网格变细 -> 采样间距按 2 倍逐层下降。
    ///   如果 LOD 不随深度变化 (我第一版的错误), 细分只会产生更多同样粗的块,
    ///   误差永不下降 -> 无限细分。
    [[nodiscard]] int LodForDepth(uint32_t depth) const noexcept;

    /// 该深度、该 LOD 下块内的采样格宽 (米)。
    ///   cellSize = 块边长 / (2 << lod - 1) 个四边形
    [[nodiscard]] float CellSize(uint32_t depth, int lod) const noexcept;

    /// 估算块在给定 LOD 下的几何误差 (米)。
    /// 用"真实地形 vs 该级别双线性重建"的最大偏差度量 ——
    /// 平坦处接近 0, 山区较大, 因此具备地形自适应能力。
    [[nodiscard]] float EstimateGeometricError(const ChunkBounds& bounds, int lod) const;

    /// 供测试/调试: 该 LOD 下每边的采样点数。
    [[nodiscard]] int SamplesPerSide(int lod) const noexcept;

private:
    const HeightField& field_;
    QuadtreeConfig     config_;

    /// @param out           选择结果
    /// @param cellPixelLimit 本次生效的格宽上限 (像素)。正常情况下等于
    ///        config_.maxCellPixels; 超预算时 Select 会临时放宽它重试。
    void Subdivide(const ChunkBounds& bounds,
                   uint32_t depth,
                   const CameraParams& camera,
                   const float planes[6][4],
                   LodSelection& out,
                   float cellPixelLimit) const;
};

/// 构建视锥的 6 个平面 (已归一化)。每个平面存 (a,b,c,d),
/// a*x + b*y + c*z + d >= 0 表示点在平面内侧。顺序: 近, 远, 上, 下, 右, 左。
void BuildFrustumPlanes(const CameraParams& camera, float outPlanes[6][4]) noexcept;

}  // namespace vte::terrain
