// ============================================================================
//  高度图导出实现 (PNG / RAW / CSV / 报告)
// ============================================================================
#include <vte/terrain/heightmap_io.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace vte::terrain {
namespace {

// ---------------------------------------------------------------------------
//  CRC32 / Adler32
// ---------------------------------------------------------------------------
uint32_t Crc32(const uint8_t* data, size_t n, uint32_t crc = 0xFFFFFFFFu) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc;
}

uint32_t Adler32(const uint8_t* data, size_t n) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void PutBE32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void PutChunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data) {
    PutBE32(out, static_cast<uint32_t>(data.size()));
    const size_t typeStart = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    const uint32_t crc = Crc32(out.data() + typeStart, 4 + data.size()) ^ 0xFFFFFFFFu;
    PutBE32(out, crc);
}

/// 最简 Deflate: 只发"存储块"(BTYPE=00), 不压缩。zlib 包一层。
std::vector<uint8_t> ZlibStore(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> z;
    z.push_back(0x78);
    z.push_back(0x01);
    size_t pos = 0;
    const size_t total = raw.size();
    do {
        const size_t chunk = std::min<size_t>(65535, total - pos);
        const bool final = (pos + chunk >= total);
        z.push_back(final ? 0x01 : 0x00);
        const uint16_t len = static_cast<uint16_t>(chunk);
        const uint16_t nlen = static_cast<uint16_t>(~len);
        z.push_back(static_cast<uint8_t>(len & 0xFF));
        z.push_back(static_cast<uint8_t>(len >> 8));
        z.push_back(static_cast<uint8_t>(nlen & 0xFF));
        z.push_back(static_cast<uint8_t>(nlen >> 8));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                 raw.begin() + static_cast<std::ptrdiff_t>(pos + chunk));
        pos += chunk;
    } while (pos < total);
    const uint32_t ad = Adler32(raw.data(), raw.size());
    z.push_back(static_cast<uint8_t>(ad >> 24));
    z.push_back(static_cast<uint8_t>(ad >> 16));
    z.push_back(static_cast<uint8_t>(ad >> 8));
    z.push_back(static_cast<uint8_t>(ad));
    return z;
}

bool WritePng(const std::string& path, int width, int height, int bitDepth, int colorType,
              const std::vector<uint8_t>& scanlines) {
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

    std::vector<uint8_t> ihdr;
    PutBE32(ihdr, static_cast<uint32_t>(width));
    PutBE32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(static_cast<uint8_t>(bitDepth));
    ihdr.push_back(static_cast<uint8_t>(colorType));
    ihdr.push_back(0);   // compression
    ihdr.push_back(0);   // filter
    ihdr.push_back(0);   // interlace
    PutChunk(png, "IHDR", ihdr);

    const std::vector<uint8_t> idat = ZlibStore(scanlines);
    PutChunk(png, "IDAT", idat);
    PutChunk(png, "IEND", {});

    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(f);
}

}  // namespace

// ---------------------------------------------------------------------------
//  导出
// ---------------------------------------------------------------------------
bool WriteHeightmapPng16(const Heightmap& map, const std::string& path) {
    if (map.width < 1 || map.height < 1 || map.heights.size() != static_cast<size_t>(map.width) * map.height) {
        return false;
    }
    const float lo = map.Min(), hi = map.Max();
    const float span = std::max(hi - lo, 1.0e-6f);

    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(map.height) * (1 + map.width * 2));
    for (int z = 0; z < map.height; ++z) {
        raw.push_back(0);   // filter type 0 (None)
        for (int x = 0; x < map.width; ++x) {
            const float t = (map.At(x, z) - lo) / span;
            const uint16_t v = static_cast<uint16_t>(std::lround(std::clamp(t, 0.0f, 1.0f) * 65535.0f));
            raw.push_back(static_cast<uint8_t>(v >> 8));
            raw.push_back(static_cast<uint8_t>(v & 0xFF));
        }
    }
    return WritePng(path, map.width, map.height, 16, 0, raw);
}

bool WriteHeightmapRaw16(const Heightmap& map, const std::string& path) {
    if (map.width < 1 || map.height < 1 || map.heights.size() != static_cast<size_t>(map.width) * map.height) {
        return false;
    }
    const float lo = map.Min(), hi = map.Max();
    const float span = std::max(hi - lo, 1.0e-6f);

    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    for (float h : map.heights) {
        const float t = (h - lo) / span;
        const uint16_t v = static_cast<uint16_t>(std::lround(std::clamp(t, 0.0f, 1.0f) * 65535.0f));
        const char bytes[2] = {static_cast<char>(v & 0xFF), static_cast<char>(v >> 8)};
        f.write(bytes, 2);
    }
    return static_cast<bool>(f);
}

bool WriteHeightmapPreviewPng(const Heightmap& map, const std::string& path) {
    if (map.width < 1 || map.height < 1 || map.heights.size() != static_cast<size_t>(map.width) * map.height) {
        return false;
    }
    const float lo = map.Min(), hi = map.Max();
    const float span = std::max(hi - lo, 1.0e-6f);
    const float inv2 = 1.0f / (2.0f * std::max(map.cellSize, 1.0e-6f));

    // 光照方向 (从西北上方照下来), 归一化
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(map.height) * (1 + map.width * 3));
    for (int z = 0; z < map.height; ++z) {
        raw.push_back(0);
        for (int x = 0; x < map.width; ++x) {
            const int xm = std::max(x - 1, 0), xp = std::min(x + 1, map.width - 1);
            const int zm = std::max(z - 1, 0), zp = std::min(z + 1, map.height - 1);
            const float gx = (map.At(xp, z) - map.At(xm, z)) * inv2;
            const float gz = (map.At(x, zp) - map.At(x, zm)) * inv2;
            // 法线 = normalize(-gx, 1, -gz)
            float nx = -gx, ny = 1.0f, nz = -gz;
            const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            nx /= nl; ny /= nl; nz /= nl;
            // 光方向 = normalize(-0.5, 1, -0.5) (西北)
            const float shade = std::clamp(nx * -0.408f + ny * 0.816f + nz * -0.408f, 0.0f, 1.0f);
            const float lt = (map.At(x, z) - lo) / span;

            // 色带: 低=草绿 -> 中=棕 -> 高=灰白
            float r, g, b;
            if (lt < 0.5f) {
                const float t = lt * 2.0f;
                r = 86.0f + (140.0f - 86.0f) * t;
                g = 132.0f + (116.0f - 132.0f) * t;
                b = 76.0f + (92.0f - 76.0f) * t;
            } else {
                const float t = (lt - 0.5f) * 2.0f;
                // 高处不用纯白 —— 不然草原上最高的缓坡看起来像雪山
                r = 140.0f + (190.0f - 140.0f) * t;
                g = 116.0f + (172.0f - 116.0f) * t;
                b = 92.0f  + (140.0f - 92.0f) * t;
            }
            const float k = 0.35f + 0.65f * shade;
            raw.push_back(static_cast<uint8_t>(std::clamp(r * k, 0.0f, 255.0f)));
            raw.push_back(static_cast<uint8_t>(std::clamp(g * k, 0.0f, 255.0f)));
            raw.push_back(static_cast<uint8_t>(std::clamp(b * k, 0.0f, 255.0f)));
        }
    }
    return WritePng(path, map.width, map.height, 8, 2, raw);
}

bool WriteHeightmapParamsCsv(const Heightmap& map, const PresetSpec& spec, const GenConfig& cfg,
                             const GenResult& result, const std::string& path) {
    std::ofstream f(path);
    if (!f) return false;
    const auto& s = result.stats;
    f << "key,value\n";
    f << "preset," << spec.name << "\n";
    f << "label," << spec.label << "\n";
    f << "seed," << cfg.seed << "\n";
    f << "terrainCode," << MakeTerrainCode(cfg.kind, cfg.seed) << "\n";
    f << "resolution," << map.width << "x" << map.height << "\n";
    f << "worldSizeM," << (map.cellSize * (map.width - 1)) << "\n";
    f << "cellSizeM," << map.cellSize << "\n";
    f << "heightMinM," << map.Min() << "\n";
    f << "heightMaxM," << map.Max() << "\n";
    f << "reliefM," << s.relief << "\n";
    f << "targetRangeM," << spec.targetRange << "\n";
    f << "baseWavelengthM," << result.finalBaseWavelength << "\n";
    f << "macroOctaves," << spec.macroOctaves << "\n";
    f << "detailWavelengthM," << result.finalDetailWavelength << "\n";
    f << "detailRatio," << result.finalDetailRatio << "\n";
    f << "smoothPasses," << result.finalSmoothPasses << "\n";
    f << "attempts," << result.attempts.size() << "\n";
    f << "slopeMeanDeg," << s.slopeMeanDeg << "\n";
    f << "slopeP95Deg," << s.slopeP95Deg << "\n";
    f << "slopeMaxDeg," << s.slopeMaxDeg << "\n";
    f << "heightP5M," << s.p5 << "\n";
    f << "heightP50M," << s.p50 << "\n";
    f << "heightP95M," << s.p95 << "\n";
    f << "humanAnchorM,1.7\n";
    f << "treeAnchorM,15\n";
    f << "humanScale," << s.humanScale << "\n";
    f << "treeScale," << s.treeScale << "\n";
    f << "pass," << (result.ok ? 1 : 0) << "\n";
    return static_cast<bool>(f);
}

bool WriteHeightmapReport(const GenResult& result, const PresetSpec& spec, const GenConfig& cfg,
                          const std::string& path) {
    std::ofstream f(path);
    if (!f) return false;
    const auto& s = result.stats;
    f << "==== 地形自检报告 ====\n";
    f << "预设: " << spec.label << " (" << spec.name << ")  seed=" << cfg.seed
      << "  地形码: " << MakeTerrainCode(cfg.kind, cfg.seed) << "\n";
    f << "分辨率: " << result.map.width << "x" << result.map.height
      << "  格距: " << result.map.cellSize << " m\n\n";
    f << "---- 尝试记录 ----\n";
    for (const auto& a : result.attempts) {
        f << "  #" << a.index << ": 基线波长=" << a.baseWavelength
          << "m 细节波长=" << a.detailWavelength << "m 细节占比="
          << (a.detailRatio * 100.0f) << "% 平滑=" << a.smoothPasses << " -> "
          << (a.ok ? "PASS" : ("FAIL: " + a.reason)) << "\n";
    }
    f << "\n---- 统计 ----\n";
    f << "高度 min=" << s.minHeight << " m  max=" << s.maxHeight << " m\n";
    f << "高度 p5=" << s.p5 << "  p50=" << s.p50 << "  p95=" << s.p95 << " (m)\n";
    f << "相对高差 = " << s.relief << " m  (要求 [" << spec.rangeMin << ", "
      << spec.rangeMax << "])\n";
    f << "坡度 均值=" << s.slopeMeanDeg << "度  p95=" << s.slopeP95Deg
      << "度  最大=" << s.slopeMaxDeg << "度  (要求均值 [" << spec.meanSlopeMin
      << ", " << spec.meanSlopeMax << "]度, 局部最大 <= " << spec.localSlopeMax << "度)\n";
    f << "高频细节占比 = " << (s.detailRatio * 100.0f) << "%  (要求 <= 10%)\n";
    f << "尺度锚点: 1.7m 人形 -> 高差/1.7 = " << s.humanScale
      << "x ; 15m 树 -> 高差/15 = " << s.treeScale << "x\n";
    f << "判定: " << (result.ok ? "PASS" : ("FAIL (" + result.failReason + ")")) << "\n";
    return static_cast<bool>(f);
}

}  // namespace vte::terrain
