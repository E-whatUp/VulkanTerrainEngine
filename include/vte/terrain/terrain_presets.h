// ============================================================================
//  按"可测量属性"约束的地形预设生成器
// ----------------------------------------------------------------------------
//  设计原则 (参考 osfv/talus 的思路: 用 relief / slope 这类**可测量**的属性
//  来约束地形, 而不是靠"看起来像山"这种形容词):
//
//    1. 所有高度单位 = 米, 1 单位 = 1 米。**绝不**把归一化噪声值直接当高度。
//    2. 低频 fBm 做宏观基底 -> 归一到目标相对高差 (relief);
//       高频细节单独一层, 振幅严格 <= 总相对高差的 10%。
//    3. 生成后必须自检: 高度分位 / 相对高差 / 坡度统计;
//       某条不达标就调整频率、振幅、平滑次数重试 (最多 maxAttempts 次),
//       并把每次失败原因记下来。
//    4. 尺度锚点: 1.7 m 人形 + 15 m 树, 用"高差 / 锚点高度"的倍数检验
//       地形尺度是否合理 (丘陵/山地必须远高于人)。
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vte::terrain {

enum class TerrainPresetKind { Grassland, Hills, Mountains };

/// 预设的硬约束 + 噪声参数。
struct PresetSpec {
    const char* name  = "";        ///< 机器名: grassland / hills / mountains
    const char* label = "";        ///< 中文名: 草原 / 丘陵 / 山地

    // ---- 硬约束 (验收标准) ----
    float rangeMin      = 0.0f;    ///< 相对高差下限 (米)
    float rangeMax      = 1.0e9f;  ///< 相对高差上限 (米)
    float meanSlopeMin  = 0.0f;    ///< 平均坡度下限 (度)
    float meanSlopeMax  = 90.0f;   ///< 平均坡度上限 (度)
    float localSlopeMax = 90.0f;   ///< 局部最大坡度上限 (度)

    /// 要求高差 >= 10 x 1.7m 且 >= 15m —— "远高于人, 也放得下一棵树"。
    bool requireTallPeaks = false;

    // ---- 生成参数 ----
    float targetRange     = 100.0f;  ///< 目标相对高差 (米), 必须在 [rangeMin, rangeMax] 内
    float baseWavelength  = 1000.0f; ///< 宏观 fBm 的基础波长 (米)
    int   macroOctaves    = 4;
    float detailWavelength = 100.0f; ///< 细节层的基础波长 (米)
    float detailRatio      = 0.06f;  ///< 细节振幅 / 目标高差, 必须 <= 0.10
    int   smoothPasses     = 1;      ///< 3x3 盒式模糊次数 (平滑削尖峰)
    float worldSize        = 2048.0f;///< 默认世界边长 (米)
    int   resolution       = 512;    ///< 默认每边采样点数
};

/// 预设规格查询 / 名字解析。
[[nodiscard]] const PresetSpec& PresetSpecOf(TerrainPresetKind kind);
[[nodiscard]] bool ParsePresetName(const std::string& name, TerrainPresetKind& out);
[[nodiscard]] const char* PresetName(TerrainPresetKind kind);

// ---------------------------------------------------------------------------
//  "地形码": 一个能记住/分享别人也能复现同一个地形的短字符串
// ---------------------------------------------------------------------------
//  格式: <预设首字母>-<种子>
//    G-1337 = 草原 seed 1337
//    H-42   = 丘陵 seed 42
//    M-2026 = 山地 seed 2026
//  种子部分也可以写任意文字 (例如 H-小山坡), 会确定性哈希成 32 位种子;
//  规范化后的地形码永远带数字种子, 例如 H-小山坡 -> H-<数字>。
[[nodiscard]] std::string MakeTerrainCode(TerrainPresetKind kind, uint32_t seed);

/// 解析地形码。也接受纯数字种子 (只用种子, 不改预设), 以及"预设名-种子"。
/// @return false 表示无法解析 (空串等)。
[[nodiscard]] bool ParseTerrainCode(const std::string& code, TerrainPresetKind& kind, uint32_t& seed);

/// 以米为单位的高度图 (行优先, 行 = z, 列 = x)。
struct Heightmap {
    int width  = 0;
    int height = 0;
    float cellSize = 1.0f;              ///< 采样间距 (米)
    std::vector<float> heights;         ///< 米

    [[nodiscard]] float At(int x, int z) const noexcept {
        return heights[static_cast<size_t>(z) * static_cast<size_t>(width) + static_cast<size_t>(x)];
    }
    [[nodiscard]] float Min() const noexcept;
    [[nodiscard]] float Max() const noexcept;
};

/// 自检统计。
struct TerrainStats {
    float minHeight = 0.0f;
    float maxHeight = 0.0f;
    float p5 = 0.0f, p50 = 0.0f, p95 = 0.0f;
    float relief = 0.0f;                ///< max - min, 米

    float slopeMeanDeg = 0.0f;          ///< 平均坡度 (度)
    float slopeP95Deg  = 0.0f;          ///< 坡度 p95 (度)
    float slopeMaxDeg  = 0.0f;          ///< 局部最大坡度 (度)

    float detailRatio = 0.0f;           ///< 实际高频细节振幅 / 相对高差 (0..1)
    float humanScale = 0.0f;            ///< 相对高差 / 1.7m
    float treeScale  = 0.0f;            ///< 相对高差 / 15m
};

/// 单次尝试的记录 (自检失败原因)。
struct GenAttempt {
    int         index = 0;
    bool        ok = false;
    std::string reason;                 ///< 失败原因; 成功时为空
    // 该次使用的 (可能已调整过的) 参数
    float baseWavelength = 0.0f;
    float detailWavelength = 0.0f;
    float detailRatio = 0.0f;
    int   smoothPasses = 0;
};

struct GenConfig {
    TerrainPresetKind kind = TerrainPresetKind::Hills;
    uint32_t seed = 1337u;
    int   resolution = 0;               ///< 0 = 用预设默认
    float worldSize  = 0.0f;            ///< 0 = 用预设默认
    int   maxAttempts = 20;
};

struct GenResult {
    Heightmap map;
    TerrainStats stats;
    std::vector<GenAttempt> attempts;
    bool ok = false;
    std::string failReason;
    // 成功那次的最终参数
    float finalBaseWavelength = 0.0f;
    float finalDetailWavelength = 0.0f;
    float finalDetailRatio = 0.0f;
    int   finalSmoothPasses = 0;
};

/// 生成 + 自检 + 自动重试。seed 相同则结果完全可复现。
/// @param log 可为空; 非空时追加每次尝试的说明 (便于直接打印)。
[[nodiscard]] GenResult GenerateTerrainPreset(const GenConfig& config, std::string* log = nullptr);

/// 直接用给定的规格生成 (测试用: 可以传一个刻意不达标的规格来验证重试逻辑)。
[[nodiscard]] GenResult GenerateTerrainWithSpec(const PresetSpec& spec, const GenConfig& config,
                                                std::string* log = nullptr);

/// 计算一张高度图的统计 (供生成器和测试复用)。
[[nodiscard]] TerrainStats ComputeTerrainStats(const Heightmap& map, float detailRatio = 0.0f);

/// 对给定规格判定是否通过, 并给出失败原因 (空串 = 通过)。
[[nodiscard]] std::string ValidateTerrain(const TerrainStats& stats, const PresetSpec& spec);

}  // namespace vte::terrain
