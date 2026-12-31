// ============================================================================
//  地形预设生成器实现
// ----------------------------------------------------------------------------
//  宏观基底 -> 归一到目标相对高差 -> 叠加受控高频细节 -> 平滑 -> 自检
//  任何一条硬约束不满足就调整 (频率 / 细节振幅 / 平滑次数) 重试,
//  最多 GenConfig::maxAttempts 次 (默认 20)。
// ============================================================================

#include <vte/terrain/terrain_presets.h>

#include <vte/terrain/noise.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <sstream>
#include <utility>

namespace vte::terrain {
namespace {

constexpr float kHumanHeight = 1.7f;   // 米
constexpr float kTreeHeight  = 15.0f;  // 米
constexpr float kPi = 3.14159265358979323846f;

float Deg(float rad) { return rad * 180.0f / kPi; }

/// 线性插值分位数 (p ∈ [0,1])。v 必须已排序。
float Percentile(const std::vector<float>& v, float p) {
    if (v.empty()) return 0.0f;
    if (v.size() == 1) return v[0];
    const float pos = p * static_cast<float>(v.size() - 1);
    const size_t i0 = static_cast<size_t>(pos);
    const size_t i1 = std::min(i0 + 1, v.size() - 1);
    const float t = pos - static_cast<float>(i0);
    return v[i0] + (v[i1] - v[i0]) * t;
}

/// 3x3 盒式模糊一遍 (边界复制), 削尖峰最便宜的办法。
void BoxBlur(std::vector<float>& h, int n) {
    std::vector<float> tmp(h.size());
    for (int z = 0; z < n; ++z) {
        for (int x = 0; x < n; ++x) {
            float sum = 0.0f;
            for (int dz = -1; dz <= 1; ++dz) {
                const int zz = std::clamp(z + dz, 0, n - 1);
                for (int dx = -1; dx <= 1; ++dx) {
                    const int xx = std::clamp(x + dx, 0, n - 1);
                    sum += h[static_cast<size_t>(zz) * n + xx];
                }
            }
            tmp[static_cast<size_t>(z) * n + x] = sum / 9.0f;
        }
    }
    h.swap(tmp);
}

}  // namespace

// ---------------------------------------------------------------------------
//  预设规格
// ---------------------------------------------------------------------------
const PresetSpec& PresetSpecOf(TerrainPresetKind kind) {
    // 数值是"目标 + 约束"的组合: 先按目标生成, 自检不达标会自动调整。
    static const PresetSpec grassland{
        "grassland", "草原",
        /*rangeMin*/ 0.0f, /*rangeMax*/ 15.0f,
        /*meanSlopeMin*/ 0.0f, /*meanSlopeMax*/ 5.0f,
        /*localSlopeMax*/ 8.0f,
        /*requireTallPeaks*/ false,
        /*targetRange*/ 11.0f,
        /*baseWavelength*/ 620.0f,
        /*macroOctaves*/ 4,
        /*detailWavelength*/ 90.0f,
        /*detailRatio*/ 0.06f,
        /*smoothPasses*/ 2,
        /*worldSize*/ 1024.0f,
        /*resolution*/ 512,
    };

    static const PresetSpec hills{
        "hills", "丘陵",
        /*rangeMin*/ 50.0f, /*rangeMax*/ 200.0f,
        /*meanSlopeMin*/ 5.0f, /*meanSlopeMax*/ 15.0f,
        /*localSlopeMax*/ 45.0f,
        /*requireTallPeaks*/ true,
        /*targetRange*/ 120.0f,
        /*baseWavelength*/ 1500.0f,
        /*macroOctaves*/ 5,
        /*detailWavelength*/ 190.0f,
        /*detailRatio*/ 0.07f,
        /*smoothPasses*/ 1,
        /*worldSize*/ 4096.0f,
        /*resolution*/ 512,
    };

    static const PresetSpec mountains{
        "mountains", "山地",
        /*rangeMin*/ 200.01f, /*rangeMax*/ 1.0e9f,   // 约束是 "> 200 m", 用 200.01 表达严格大于
        /*meanSlopeMin*/ 15.0f, /*meanSlopeMax*/ 35.0f,
        /*localSlopeMax*/ 80.0f,
        /*requireTallPeaks*/ true,
        /*targetRange*/ 320.0f,
        /*baseWavelength*/ 1500.0f,
        /*macroOctaves*/ 5,
        /*detailWavelength*/ 170.0f,
        /*detailRatio*/ 0.08f,
        /*smoothPasses*/ 0,
        /*worldSize*/ 4096.0f,
        /*resolution*/ 512,
    };

    switch (kind) {
        case TerrainPresetKind::Grassland: return grassland;
        case TerrainPresetKind::Hills:     return hills;
        case TerrainPresetKind::Mountains: return mountains;
    }
    return hills;
}

bool ParsePresetName(const std::string& name, TerrainPresetKind& out) {
    if (name == "grassland" || name == "草原") { out = TerrainPresetKind::Grassland; return true; }
    if (name == "hills" || name == "丘陵")     { out = TerrainPresetKind::Hills;     return true; }
    if (name == "mountains" || name == "mountain" || name == "山地") { out = TerrainPresetKind::Mountains; return true; }
    return false;
}

const char* PresetName(TerrainPresetKind kind) {
    switch (kind) {
        case TerrainPresetKind::Grassland: return "grassland";
        case TerrainPresetKind::Hills:     return "hills";
        case TerrainPresetKind::Mountains: return "mountains";
    }
    return "hills";
}

// ---------------------------------------------------------------------------
//  地形码
// ---------------------------------------------------------------------------
namespace {

char CodeLetter(TerrainPresetKind kind) {
    switch (kind) {
        case TerrainPresetKind::Grassland: return 'G';
        case TerrainPresetKind::Hills:     return 'H';
        case TerrainPresetKind::Mountains: return 'M';
    }
    return 'H';
}

bool PresetFromLetter(char c, TerrainPresetKind& out) {
    switch (c) {
        case 'G': case 'g': out = TerrainPresetKind::Grassland; return true;
        case 'H': case 'h': out = TerrainPresetKind::Hills;     return true;
        case 'M': case 'm': out = TerrainPresetKind::Mountains; return true;
        default: return false;
    }
}

/// 32 位 FNV-1a: 把任意文字 (UTF-8) 变成确定性的种子。
uint32_t HashText(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h == 0u ? 1u : h;
}

std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

}  // namespace

std::string MakeTerrainCode(TerrainPresetKind kind, uint32_t seed) {
    return std::string(1, CodeLetter(kind)) + "-" + std::to_string(seed);
}

bool ParseTerrainCode(const std::string& raw, TerrainPresetKind& kind, uint32_t& seed) {
    const std::string s = Trim(raw);
    if (s.empty()) return false;

    const std::string* seedText = &s;
    std::string rest;

    // "<预设字母>-<种子>" 或 "<预设名>-<种子>"
    const size_t dash = s.find('-');
    if (dash != std::string::npos) {
        const std::string head = s.substr(0, dash);
        TerrainPresetKind k = kind;
        bool okHead = false;
        if (head.size() == 1) {
            okHead = PresetFromLetter(head[0], k);
        } else {
            okHead = ParsePresetName(head, k);
        }
        if (okHead) {
            kind = k;
            rest = Trim(s.substr(dash + 1));
            seedText = &rest;
        }
    }
    if (seedText->empty()) return false;

    // 纯数字? 否则按文字哈希
    bool allDigits = true;
    for (char c : *seedText) if (c < '0' || c > '9') { allDigits = false; break; }
    if (allDigits) {
        errno = 0;
        const unsigned long long v = std::strtoull(seedText->c_str(), nullptr, 10);
        seed = static_cast<uint32_t>(v & 0xFFFFFFFFull);
    } else {
        seed = HashText(*seedText);
    }
    return true;
}

// ---------------------------------------------------------------------------
//  Heightmap
// ---------------------------------------------------------------------------
float Heightmap::Min() const noexcept {
    return heights.empty() ? 0.0f : *std::min_element(heights.begin(), heights.end());
}
float Heightmap::Max() const noexcept {
    return heights.empty() ? 0.0f : *std::max_element(heights.begin(), heights.end());
}

// ---------------------------------------------------------------------------
//  统计
// ---------------------------------------------------------------------------
TerrainStats ComputeTerrainStats(const Heightmap& map, float detailRatio) {
    TerrainStats s;
    if (map.width < 2 || map.height < 2 || map.heights.empty()) return s;

    std::vector<float> sorted = map.heights;
    std::sort(sorted.begin(), sorted.end());
    s.minHeight = sorted.front();
    s.maxHeight = sorted.back();
    s.relief    = s.maxHeight - s.minHeight;
    s.p5  = Percentile(sorted, 0.05f);
    s.p50 = Percentile(sorted, 0.50f);
    s.p95 = Percentile(sorted, 0.95f);

    const int n = map.width;
    const float inv2 = 1.0f / (2.0f * map.cellSize);
    std::vector<float> slopes;
    slopes.reserve(static_cast<size_t>((n - 2) * (n - 2)));

    double sum = 0.0;
    float maxSlope = 0.0f;
    for (int z = 1; z < n - 1; ++z) {
        for (int x = 1; x < n - 1; ++x) {
            const float gx = (map.At(x + 1, z) - map.At(x - 1, z)) * inv2;
            const float gz = (map.At(x, z + 1) - map.At(x, z - 1)) * inv2;
            const float slope = Deg(std::atan(std::sqrt(gx * gx + gz * gz)));
            slopes.push_back(slope);
            sum += slope;
            if (slope > maxSlope) maxSlope = slope;
        }
    }
    if (!slopes.empty()) {
        s.slopeMeanDeg = static_cast<float>(sum / static_cast<double>(slopes.size()));
        std::sort(slopes.begin(), slopes.end());
        s.slopeP95Deg = Percentile(slopes, 0.95f);
        s.slopeMaxDeg = maxSlope;
    }

    s.detailRatio = detailRatio;
    s.humanScale  = (s.relief > 0.0f) ? s.relief / kHumanHeight : 0.0f;
    s.treeScale   = (s.relief > 0.0f) ? s.relief / kTreeHeight : 0.0f;
    return s;
}

// ---------------------------------------------------------------------------
//  验收
// ---------------------------------------------------------------------------
std::string ValidateTerrain(const TerrainStats& s, const PresetSpec& spec) {
    std::ostringstream oss;

    if (s.relief < spec.rangeMin || s.relief > spec.rangeMax) {
        oss << "相对高差 " << s.relief << " m 不在允许范围 [" << spec.rangeMin
            << ", " << spec.rangeMax << "] 内; ";
    }
    if (s.slopeMeanDeg < spec.meanSlopeMin || s.slopeMeanDeg > spec.meanSlopeMax) {
        oss << "平均坡度 " << s.slopeMeanDeg << "° 不在允许范围 [" << spec.meanSlopeMin
            << "°, " << spec.meanSlopeMax << "°] 内; ";
    }
    if (s.slopeMaxDeg > spec.localSlopeMax) {
        oss << "局部最大坡度 " << s.slopeMaxDeg << "° 超过上限 " << spec.localSlopeMax << "°; ";
    }
    if (s.detailRatio > 0.10f) {
        oss << "高频细节占比 " << (s.detailRatio * 100.0f) << "% 超过 10%; ";
    }
    if (s.relief < kHumanHeight) {
        oss << "相对高差 " << s.relief << " m 不足 1.7 m 人形锚点; ";
    }
    if (spec.requireTallPeaks) {
        // "山顶不得低于 1.7 m 人形锚点, 实际应远高于人": 高差至少 10 个人高。
        if (s.relief < kHumanHeight * 10.0f) {
            oss << "相对高差 " << s.relief << " m 未达到人形锚点 (1.7 m) 的 10 倍; ";
        }
        if (s.relief < kTreeHeight) {
            oss << "相对高差 " << s.relief << " m 放不下 15 m 树锚点; ";
        }
    }

    std::string r = oss.str();
    if (!r.empty()) r += "(锚点倍数: 人 " + std::to_string(s.humanScale) +
                         "x, 树 " + std::to_string(s.treeScale) + "x)";
    return r;
}

// ---------------------------------------------------------------------------
//  生成
// ---------------------------------------------------------------------------
GenResult GenerateTerrainPreset(const GenConfig& cfg, std::string* log) {
    return GenerateTerrainWithSpec(PresetSpecOf(cfg.kind), cfg, log);
}

GenResult GenerateTerrainWithSpec(const PresetSpec& spec, const GenConfig& cfg, std::string* log) {
    const int n = (cfg.resolution > 0) ? cfg.resolution : spec.resolution;
    const float world = (cfg.worldSize > 0.0f) ? cfg.worldSize : spec.worldSize;
    const int maxAttempts = std::max(1, cfg.maxAttempts);

    GenResult result;

    Heightmap map;
    map.width = n;
    map.height = n;
    map.cellSize = world / static_cast<float>(n - 1);
    map.heights.resize(static_cast<size_t>(n) * n);

    // 可调整参数 (每次失败都会在此基础上调整)
    float baseWl       = spec.baseWavelength;
    float detailWl     = spec.detailWavelength;
    float detailRatio  = spec.detailRatio;
    int   smoothPasses = spec.smoothPasses;

    noise::Perlin2D macroNoise(cfg.seed * 2654435761u + 17u);
    noise::Perlin2D detailNoise(cfg.seed * 40503u + 91u);

    std::vector<float> macro(static_cast<size_t>(n) * n);
    std::vector<float> detail(static_cast<size_t>(n) * n);

    for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
        // ---- 1) 宏观基底 (低频 fBm) ----
        noise::FbmParams mp;
        mp.octaves    = spec.macroOctaves;
        mp.frequency  = 1.0f / baseWl;
        mp.amplitude  = 1.0f;
        mp.lacunarity = 2.0f;
        mp.gain       = 0.5f;

        // ---- 2) 细节层 (高频 fBm), 振幅 = detailRatio * targetRange ----
        noise::FbmParams dp;
        dp.octaves    = 3;
        dp.frequency  = 1.0f / detailWl;
        dp.amplitude  = 1.0f;
        dp.lacunarity = 2.0f;
        dp.gain       = 0.5f;

        float macroMin = 1.0e30f, macroMax = -1.0e30f;
        float detMin = 1.0e30f, detMax = -1.0e30f;
        for (int z = 0; z < n; ++z) {
            for (int x = 0; x < n; ++x) {
                const float wx = static_cast<float>(x) * map.cellSize;
                const float wz = static_cast<float>(z) * map.cellSize;
                const size_t i = static_cast<size_t>(z) * n + x;
                macro[i]  = noise::Fbm(macroNoise,  {wx, wz}, mp);
                detail[i] = noise::Fbm(detailNoise, {wx, wz}, dp);
                macroMin = std::min(macroMin, macro[i]);
                macroMax = std::max(macroMax, macro[i]);
                detMin = std::min(detMin, detail[i]);
                detMax = std::max(detMax, detail[i]);
            }
        }
        const float macroSpan = std::max(macroMax - macroMin, 1.0e-6f);
        const float detSpan   = std::max(detMax - detMin, 1.0e-6f);

        // ---- 3) 组装: 宏观归一到 [0, targetRange], 再加细节 ----
        const float detailAmp = detailRatio * spec.targetRange;
        for (size_t i = 0; i < macro.size(); ++i) {
            const float mN = (macro[i] - macroMin) / macroSpan;                 // [0,1]
            const float dN = (detail[i] - detMin) / detSpan * 2.0f - 1.0f;      // [-1,1]
            map.heights[i] = mN * spec.targetRange + dN * detailAmp;
        }

        // ---- 4) 平滑削尖峰 ----
        for (int p = 0; p < smoothPasses; ++p) BoxBlur(map.heights, n);

        // ---- 5) 重新归一到目标相对高差 (保证 range 落在预设窗口内) ----
        float lo = map.Min(), hi = map.Max();
        const float rawRelief = std::max(hi - lo, 1.0e-6f);
        const float scale = spec.targetRange / rawRelief;
        for (float& h : map.heights) h = (h - lo) * scale;

        // 细节实际占比 = 细节振幅 / 重新归一前的相对高差 (归一前后比例不变)
        const float actualDetailRatio = detailAmp / rawRelief;

        // ---- 6) 自检 ----
        TerrainStats stats = ComputeTerrainStats(map, actualDetailRatio);
        const std::string reason = ValidateTerrain(stats, spec);

        GenAttempt att;
        att.index           = attempt;
        att.ok              = reason.empty();
        att.reason          = reason;
        att.baseWavelength  = baseWl;
        att.detailWavelength = detailWl;
        att.detailRatio     = detailRatio;
        att.smoothPasses    = smoothPasses;
        result.attempts.push_back(att);

        if (log) {
            std::ostringstream ls;
            ls << "  尝试 #" << attempt
               << ": 基线波长=" << baseWl << "m 细节波长=" << detailWl
               << "m 细节占比=" << (detailRatio * 100.0f) << "% 平滑=" << smoothPasses
               << " -> " << (att.ok ? "PASS" : ("FAIL: " + reason)) << "\n";
            *log += ls.str();
        }

        if (att.ok) {
            result.map = std::move(map);
            result.stats = stats;
            result.ok = true;
            result.finalBaseWavelength = baseWl;
            result.finalDetailWavelength = detailWl;
            result.finalDetailRatio = detailRatio;
            result.finalSmoothPasses = smoothPasses;
            return result;
        }

        // ---- 7) 按失败原因调整参数 ----
        const bool tooSteep = (stats.slopeMeanDeg > spec.meanSlopeMax) ||
                              (stats.slopeMaxDeg > spec.localSlopeMax);
        const bool tooFlat  = (stats.slopeMeanDeg < spec.meanSlopeMin);

        if (tooSteep) {
            if (smoothPasses < 8) {
                ++smoothPasses;
            } else {
                // 平滑加到顶仍太陡: 拉长波长 (降低整体坡度) + 压低细节
                baseWl *= 1.20f;
                detailWl *= 1.10f;
                detailRatio = std::max(0.01f, detailRatio * 0.75f);
            }
            if (stats.slopeMaxDeg > spec.localSlopeMax) {
                detailRatio = std::max(0.01f, detailRatio * 0.8f);
            }
        } else if (tooFlat) {
            if (smoothPasses > 0) {
                --smoothPasses;
            } else {
                baseWl *= 0.85f;            // 缩短波长 -> 更陡
                detailRatio = std::min(0.10f, detailRatio * 1.15f);
            }
        } else {
            // 仅细节占比 / 锚点类问题: 压一下细节
            if (actualDetailRatio > 0.10f) detailRatio = std::max(0.01f, detailRatio * 0.8f);
            baseWl *= 0.97f;
        }
    }

    result.map = std::move(map);
    result.stats = ComputeTerrainStats(result.map, 0.0f);
    result.ok = false;
    result.failReason = "重试 " + std::to_string(maxAttempts) + " 次仍未满足约束";
    return result;
}

}  // namespace vte::terrain
