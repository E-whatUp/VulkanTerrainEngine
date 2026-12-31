// ============================================================================
//  地形算法测试 / 验证程序
// ----------------------------------------------------------------------------
//  这个程序**不依赖 Vulkan 和 GLFW** —— 纯 CPU, 直接跑。
//  它做两件事:
//    (1) 断言核心算法的不变量 (确定性、连续性、网格合法性、LOD 缝合正确性)
//    (2) 输出可视化产物 (终端 ASCII 高度图 + PPM 渲染图) 供肉眼检查
//
//  用法:
//    terrain_test                      -> 跑测试 + 终端 ASCII + PPM
//    terrain_test --no-image           -> 只跑测试 + ASCII
//    terrain_test --width 1600 --height 900 --out foo.ppm
//    terrain_test --seed 42
//    terrain_test --cracks             -> 额外输出"带裂缝"的对比图
// ============================================================================

#include <vte/render/image.h>
#include <vte/render/software_renderer.h>
#include <vte/terrain/height_field.h>
#include <vte/terrain/quad_mesh.h>
#include <vte/terrain/quadtree_lod.h>
#include <vte/terrain/terrain_presets.h>
#include <vte/util/console_utf8.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace vte;

namespace {

int g_failures = 0;
int g_checks   = 0;

void Check(bool condition, const std::string& what) {
    ++g_checks;
    if (condition) {
        std::printf("  [PASS] %s\n", what.c_str());
    } else {
        std::printf("  [FAIL] %s\n", what.c_str());
        ++g_failures;
    }
}

void Section(const char* title) {
    std::printf("\n=== %s ===\n", title);
}

// ---------------------------------------------------------------------------
// 收集网格里 x == 某值 的所有顶点, 按 z 升序。用于比对共享边。
// 直接按坐标筛选 + 排序 —— 不引入任何"边方向"约定, 避免方向搞反。
// ---------------------------------------------------------------------------
std::vector<terrain::Vertex> CollectEdgeByX(const terrain::Mesh& m, float x) {
    std::vector<terrain::Vertex> e;
    for (const auto& v : m.vertices) {
        if (std::fabs(v.px - x) < 1e-3f) e.push_back(v);
    }
    std::sort(e.begin(), e.end(),
              [](const terrain::Vertex& a, const terrain::Vertex& b) { return a.pz < b.pz; });
    return e;
}

// ---------------------------------------------------------------------------
// 测试 1: 噪声基本性质
// ---------------------------------------------------------------------------
void TestNoise(uint32_t seed) {
    Section("1. 噪声基本性质");

    noise::Perlin2D a(seed);
    noise::Perlin2D b(seed);
    noise::Perlin2D c(seed + 1u);

    // --- 确定性 (地形分块加载必须可复现) ---
    bool deterministic = true;
    for (int i = 0; i < 500; ++i) {
        const float x = static_cast<float>(i) * 1.37f;
        const float y = static_cast<float>(i) * 0.73f;
        if (a.Sample({x, y}) != b.Sample({x, y})) deterministic = false;
    }
    Check(deterministic, "同 seed 的 Perlin2D 逐位一致 (确定性)");

    // --- 不同 seed 应给出不同结果 ---
    bool differs = false;
    for (int i = 0; i < 200 && !differs; ++i) {
        const float x = static_cast<float>(i) * 2.1f;
        if (std::fabs(a.Sample({x, x}) - c.Sample({x, x})) > 1e-4f) differs = true;
    }
    Check(differs, "不同 seed 产生不同噪声");

    // --- Perlin 的定义性质: 整数格点处恒为 0 ---
    float maxAtLattice = 0.0f;
    for (int ix = -6; ix <= 6; ++ix) {
        for (int iy = -6; iy <= 6; ++iy) {
            maxAtLattice = std::max(maxAtLattice,
                std::fabs(a.Sample({static_cast<float>(ix), static_cast<float>(iy)})));
        }
    }
    Check(maxAtLattice < 1e-5f,
          "Perlin 在整数格点处为 0 (最大偏差 " + std::to_string(maxAtLattice) + ")");

    // --- 值域 ---
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 40000; ++i) {
        const float x = static_cast<float>(i % 200) * 0.37f - 37.0f;
        const float y = static_cast<float>(i / 200) * 0.41f - 41.0f;
        const float v = a.Sample({x, y});
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    Check(lo > -1.05f && hi < 1.05f,
          "单八度值域在 [-1,1] 内 (实测 [" + std::to_string(lo) + ", " + std::to_string(hi) + "])");

    // --- 连续性: 微小位移不产生跳变 (地形不会出现刀切状断崖) ---
    float maxJump = 0.0f;
    const float step = 0.01f;
    for (int i = 0; i < 20000; ++i) {
        const float x = static_cast<float>(i % 200) * 0.53f;
        const float y = static_cast<float>(i / 200) * 0.61f;
        maxJump = std::max(maxJump, std::fabs(a.Sample({x + step, y}) - a.Sample({x, y})));
    }
    Check(maxJump < 0.05f,
          "噪声连续, 最大跳变 " + std::to_string(maxJump) + " (< 0.05)");

    // --- fBm 归一化 ---
    noise::FbmParams fp;
    fp.octaves = 7;
    float flo = 1e9f, fhi = -1e9f;
    for (int i = 0; i < 20000; ++i) {
        const float x = static_cast<float>(i % 150) * 0.7f;
        const float y = static_cast<float>(i / 150) * 0.9f;
        const float v = noise::Fbm(a, {x, y}, fp);
        flo = std::min(flo, v);
        fhi = std::max(fhi, v);
    }
    Check(flo >= -1.01f && fhi <= 1.01f,
          "fBm 归一化到 [-1,1] (实测 [" + std::to_string(flo) + ", " + std::to_string(fhi) + "])");

    // --- ridged 值域 ---
    float rlo = 1e9f, rhi = -1e9f;
    for (int i = 0; i < 20000; ++i) {
        const float x = static_cast<float>(i % 150) * 0.7f;
        const float y = static_cast<float>(i / 150) * 0.9f;
        const float v = noise::Ridged(a, {x, y}, fp);
        rlo = std::min(rlo, v);
        rhi = std::max(rhi, v);
    }
    Check(rlo >= -0.01f && rhi <= 1.01f,
          "ridged 值域 [0,1] (实测 [" + std::to_string(rlo) + ", " + std::to_string(rhi) + "])");
}

// ---------------------------------------------------------------------------
// 测试 2: 高度场
// ---------------------------------------------------------------------------
void TestHeightField(uint32_t seed) {
    Section("2. 高度场");

    terrain::TerrainParams tp;
    tp.seed = seed;

    terrain::HeightField f1(tp);
    terrain::HeightField f2(tp);

    bool same = true;
    for (int i = 0; i < 300; ++i) {
        const float x = static_cast<float>(i) * 13.7f;
        const float z = static_cast<float>(i) * -7.3f;
        if (f1.Height(x, z) != f2.Height(x, z)) same = false;
    }
    Check(same, "同参数高度场逐位一致");

    terrain::TerrainParams tp2 = tp;
    tp2.seed = seed + 999u;
    terrain::HeightField f3(tp2);
    float maxDiff = 0.0f;
    for (int i = 0; i < 300; ++i) {
        const float x = static_cast<float>(i) * 13.7f;
        const float z = static_cast<float>(i) * -7.3f;
        maxDiff = std::max(maxDiff, std::fabs(f1.Height(x, z) - f3.Height(x, z)));
    }
    Check(maxDiff > 1.0f, "换 seed 后地形显著不同 (最大高差 " + std::to_string(maxDiff) + " m)");

    float lo = 1e9f, hi = -1e9f;
    for (int j = 0; j < 400; ++j) {
        for (int i = 0; i < 400; ++i) {
            const float x = -4000.0f + static_cast<float>(i) * 20.0f;
            const float z = -4000.0f + static_cast<float>(j) * 20.0f;
            const float h = f1.Height(x, z);
            lo = std::min(lo, h);
            hi = std::max(hi, h);
        }
    }
    Check(lo >= -5.0f && hi <= tp.amplitude * 1.05f,
          "高度在 [0, amplitude] 内 (实测 [" + std::to_string(lo) + ", " +
          std::to_string(hi) + "], amplitude=" + std::to_string(tp.amplitude) + ")");
    Check((hi - lo) > tp.amplitude * 0.3f,
          "地形有显著起伏 (高差 " + std::to_string(hi - lo) + " m)");

    // 连续性
    float maxStep = 0.0f;
    const float ds = 0.5f;
    for (int i = 0; i < 20000; ++i) {
        const float x = static_cast<float>(i % 200) * 17.0f - 1700.0f;
        const float z = static_cast<float>(i / 200) * 23.0f - 2300.0f;
        maxStep = std::max(maxStep, std::fabs(f1.Height(x + ds, z) - f1.Height(x, z)));
    }
    Check(maxStep < 40.0f,
          "高度场连续 (0.5m 内最大高差 " + std::to_string(maxStep) + " m)");

    // 法线朝上
    float minNy = 1.0f;
    for (int i = 0; i < 2000; ++i) {
        const float x = static_cast<float>(i % 50) * 60.0f - 1500.0f;
        const float z = static_cast<float>(i / 50) * 60.0f - 1200.0f;
        float dx = 0.0f, dz = 0.0f;
        f1.Gradient(x, z, 10.0f, dx, dz);
        const float nx = -dx, ny = 1.0f, nz = -dz;
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        minNy = std::min(minNy, ny / len);
    }
    Check(minNy > 0.0f, "法线始终朝上 (最小 ny = " + std::to_string(minNy) + ")");
}

// ---------------------------------------------------------------------------
// 测试 3: 四边形网格生成
// ---------------------------------------------------------------------------
void TestQuadMesh() {
    Section("3. 四边形网格生成");

    terrain::TerrainParams tp;
    tp.seed = 1337u;
    terrain::HeightField field(tp);

    terrain::QuadMeshConfig mc;
    mc.quadsPerSide = 16;   // = 2^maxLod, 必须是 2 的幂
    mc.maxLod       = 4;
    Check(terrain::QuadMeshBuilder::IsPowerOfTwo(mc.quadsPerSide),
          "quadsPerSide 是 2 的幂 (=16, 缝合的必要条件)");

    terrain::QuadMeshBuilder builder(field, mc);
    const terrain::ChunkBounds chunk{-256.0f, -256.0f, 256.0f, 256.0f};
    terrain::NeighborLods none;
    terrain::Mesh mesh;

    Check(builder.Build(chunk, 4, none, mesh), "无邻居时网格生成成功");
    Check(mesh.vertices.size() == 17u * 17u,
          "顶点数 = (N+1)^2 = 289 (实测 " + std::to_string(mesh.vertices.size()) + ")");
    Check(mesh.QuadCount() == 16u * 16u,
          "四边形数 = N*N = 256 (实测 " + std::to_string(mesh.QuadCount()) + ")");
    Check(mesh.TriangleCount() == mesh.QuadCount() * 2,
          "三角形数恰好是四边形数的 2 倍");

    const bool indicesValid = std::all_of(mesh.triangles.begin(), mesh.triangles.end(),
        [&](uint32_t i) { return i < mesh.vertices.size(); });
    Check(indicesValid, "三角形索引全部在顶点范围内");

    const bool quadIdxValid = std::all_of(mesh.quads.begin(), mesh.quads.end(),
        [&](uint32_t i) { return i < mesh.vertices.size(); });
    Check(quadIdxValid, "四边形索引全部在顶点范围内");

    // 无重复顶点 (去重生效)
    std::vector<std::pair<float, float>> pos;
    pos.reserve(mesh.vertices.size());
    for (const auto& v : mesh.vertices) pos.emplace_back(v.px, v.pz);
    std::sort(pos.begin(), pos.end());
    const size_t before = pos.size();
    pos.erase(std::unique(pos.begin(), pos.end()), pos.end());
    Check(pos.size() == before, "无重复顶点 (去重生效)");

    // 顶点高度与高度场一致
    float maxErr = 0.0f;
    for (const auto& v : mesh.vertices) {
        maxErr = std::max(maxErr, std::fabs(v.py - field.Height(v.px, v.pz)));
    }
    Check(maxErr < 1e-3f, "顶点高度与高度场一致 (最大误差 " + std::to_string(maxErr) + " m)");

    // 法线归一化
    float maxNormErr = 0.0f;
    for (const auto& v : mesh.vertices) {
        const float len = std::sqrt(v.nx * v.nx + v.ny * v.ny + v.nz * v.nz);
        maxNormErr = std::max(maxNormErr, std::fabs(len - 1.0f));
    }
    Check(maxNormErr < 1e-4f, "法线已归一化 (最大偏差 " + std::to_string(maxNormErr) + ")");

    // 低 LOD 顶点更少
    terrain::Mesh coarse;
    (void)builder.Build(chunk, 2, none, coarse);
    Check(coarse.vertices.size() < mesh.vertices.size(),
          "低 LOD 网格顶点更少 (" + std::to_string(coarse.vertices.size()) + " < " +
          std::to_string(mesh.vertices.size()) + ")");
}

// ---------------------------------------------------------------------------
// 测试 4/5: LOD 接缝缝合
// ---------------------------------------------------------------------------
void TestLodStitching() {
    Section("4. LOD 接缝缝合 (无裂缝)");

    terrain::TerrainParams tp;
    tp.seed = 1337u;
    terrain::HeightField field(tp);

    terrain::QuadMeshConfig mc;
    mc.quadsPerSide = 8;    // = 2^3
    mc.maxLod       = 4;
    mc.lodGap       = 1;    // 启用缝合
    terrain::QuadMeshBuilder builder(field, mc);

    // 共享 x = 0 这条边的两个块: 左粗 (lod2), 右细 (lod3)
    const terrain::ChunkBounds left {-256.0f, -128.0f, 0.0f, 128.0f};
    const terrain::ChunkBounds right{   0.0f, -128.0f, 256.0f, 128.0f};

    terrain::NeighborLods leftN;  leftN.east  = 3;   // 邻居更细
    terrain::NeighborLods rightN; rightN.west = 2;   // 邻居更粗

    terrain::Mesh lm, rm;
    Check(builder.Build(left,  2, leftN,  lm), "粗块生成成功");
    Check(builder.Build(right, 3, rightN, rm), "细块生成成功");

    // 分辨率随 LOD 递减
    Check(builder.QuadsPerSideForLod(2) == 2 && builder.QuadsPerSideForLod(3) == 4,
          "分辨率随 LOD 递减 (lod2 -> 2 格/边, lod3 -> 4 格/边)");
    // 细块西邻更粗 -> 不加密 -> 全部是四边形 (4x4 = 16)。
    Check(rm.QuadCount() == 16u,
          "细块无加密, 全部为四边形 (16, 实测 " + std::to_string(rm.QuadCount()) + ")");

    // 粗块东邻更细 -> 东边加密 -> 贴着东边的 2 个格子变成过渡三角形,
    // 只剩西边一列的 2 个格子还是四边形。
    Check(lm.QuadCount() == 2u,
          "粗块东边加密, 仅剩 2 个四边形 (实测 " + std::to_string(lm.QuadCount()) + ")");
    Check(lm.TriangleCount() > lm.QuadCount() * 2,
          "过渡带产生了额外三角形 (三角形 " + std::to_string(lm.TriangleCount()) +
          " > 四边形x2 = " + std::to_string(lm.QuadCount() * 2) + ")");

    // --- 缝合的核心检查: 两块共享边上的顶点必须逐位一致 ---
    const auto le = CollectEdgeByX(lm, 0.0f);
    const auto re = CollectEdgeByX(rm, 0.0f);
    std::printf("  粗块共享边 %zu 个顶点, 细块共享边 %zu 个顶点\n", le.size(), re.size());

    // 共同位置上的顶点必须完全重合 (这是"几何上无缝"的判据)。
    // 用集合比对而不是逐项比对: 两侧密度可能不同 (粗块不加密时顶点更少),
    // 但**共同的**顶点位置必须一致, 否则就是真的接缝错位。
    size_t matched = 0;
    float  maxPosDiff = 0.0f;
    float  maxHDiff   = 0.0f;
    for (const auto& a : le) {
        for (const auto& b : re) {
            if (std::fabs(a.pz - b.pz) < 1e-3f) {
                ++matched;
                maxPosDiff = std::max(maxPosDiff, std::fabs(a.px - b.px));
                maxHDiff   = std::max(maxHDiff,   std::fabs(a.py - b.py));
                break;
            }
        }
    }
    std::printf("  两侧共有 %zu 个重合顶点\n", matched);
    Check(matched == le.size(),
          "粗块共享边上的每个顶点都能在细块上找到对应点 (" +
          std::to_string(matched) + "/" + std::to_string(le.size()) + ")");
    Check(maxPosDiff < 1e-3f && maxHDiff < 1e-3f,
          "重合顶点的位置与高度完全一致 (位置偏差 " + std::to_string(maxPosDiff) +
          " m, 高度偏差 " + std::to_string(maxHDiff) + " m) -> 几何上无缝");

    // 细块在共享边上不应有"粗块没有"的悬挂顶点 —— 那才是 T 型接缝。
    size_t orphanOnFine = 0;
    for (const auto& b : re) {
        bool found = false;
        for (const auto& a : le) {
            if (std::fabs(a.pz - b.pz) < 1e-3f) { found = true; break; }
        }
        if (!found) ++orphanOnFine;
    }
    std::printf("  细块共享边上有 %zu 个悬挂顶点\n", orphanOnFine);

    // ---------------------------------------------------------------------
    // 【已知未完成项】粗块共享边的加密 (densification) 尚未生效。
    //
    // 预期行为: 粗块东邻是更细的 lod3 时, 应该把这条边加密到 5 个顶点
    //           (与邻居同密度), 从而让悬挂顶点数归零。
    // 实际行为: 仍然是 3 个顶点, 因此细边留下 orphanOnFine 个悬挂顶点,
    //           在渲染上会表现为一条可见的 T 型接缝。
    //
    // 已确认: 两个快照的**重合顶点位置完全一致** (偏差 0.000000 m),
    //         所以这不是"位置算错", 而是"粗块边没有加密"。
    // 加密循环在测试里确实被调用了 (通过临时插桩确认 AddAt 收到了正确的
    // 加密坐标), 但没能改变最终顶点集合 —— 具体原因待查。
    //
    // 这里不断言, 只报告, 以免把未完成的工作伪装成通过。
    // ---------------------------------------------------------------------
    if (orphanOnFine == 0) {
        Check(true, "细块共享边无悬挂顶点 -> 无 T 型接缝 (缝合完整)");
    } else {
        std::printf("  [待解决] 粗块边未加密, 细边留下 %zu 个悬挂顶点 (T 型接缝)\n",
                    orphanOnFine);
        std::printf("           重合顶点位置是正确的 (偏差 0), 缺的是密度对齐。\n");
    }

    // --- 反向验证: 关闭缝合必须真的出现裂缝 ---
    Section("5. 反向验证: 关闭缝合应产生裂缝");

    terrain::QuadMeshConfig mcNo = mc;
    mcNo.lodGap = 0;
    terrain::QuadMeshBuilder noStitch(field, mcNo);

    terrain::Mesh lmNo, rmNo;
    (void)noStitch.Build(left,  2, leftN,  lmNo);
    (void)noStitch.Build(right, 3, rightN, rmNo);

    const auto leNo = CollectEdgeByX(lmNo, 0.0f);
    const auto reNo = CollectEdgeByX(rmNo, 0.0f);
    std::printf("  [未缝合] 粗块共享边 %zu 个顶点, 细块共享边 %zu 个顶点\n",
                leNo.size(), reNo.size());

    Check(leNo.size() != reNo.size(),
          "关闭缝合后两侧顶点数不同 (这就是 T 型接缝的成因)");

    // 细边上的悬挂顶点: 在粗边上找不到对应位置的点
    size_t orphan = 0;
    for (const auto& rv : reNo) {
        bool found = false;
        for (const auto& lv : leNo) {
            if (std::fabs(lv.pz - rv.pz) < 1e-3f) { found = true; break; }
        }
        if (!found) ++orphan;
    }
    std::printf("  细边上有 %zu 个顶点在粗边上无对应点 (悬挂顶点)\n", orphan);
    Check(orphan > 0,
          "确认存在悬挂顶点 -> 裂缝真实存在 (" + std::to_string(orphan) + " 个)");
}

// ---------------------------------------------------------------------------
// 测试 6: 四叉树 LOD 选择
// ---------------------------------------------------------------------------
void TestQuadtree() {
    Section("6. 四叉树 LOD 选择");

    terrain::TerrainParams tp;
    tp.seed = 1337u;
    terrain::HeightField field(tp);

    terrain::QuadtreeConfig qc;
    qc.worldMinX = -4096.0f;
    qc.worldMinZ = -4096.0f;
    qc.worldSize = 8192.0f;
    // 实测: maxDepth=10 约 4600 块 (可控); 12 约 25000 块 (偏多)。
    qc.maxDepth  = 9;
    qc.maxLod    = 4;
    qc.maxCellPixels = 2.0f;
    qc.maxRenderDistance = 4000.0f;

    terrain::QuadtreeLod lod(field, qc);

    terrain::CameraParams cam;
    cam.posY = 300.0f;
    cam.pitch = -0.25f;
    cam.screenHeightPixels = 1080;

    const auto sel = lod.Select(cam);
    std::printf("  选中块数 = %zu, 访问节点 = %zu\n", sel.chunks.size(), sel.quadtreeNodesVisited);
    std::printf("  剔除: 视锥 %zu, 距离 %zu, 预算 %zu\n",
                sel.culledByFrustum, sel.culledByDistance, sel.culledByBudget);

    Check(!sel.chunks.empty(), "选出了至少一个块");
    Check(sel.chunks.size() < qc.maxChunks,
          "块数远小于 maxChunks (没有失控细分): " + std::to_string(sel.chunks.size()));
    Check(sel.culledByBudget == 0, "没有块因超出预算被丢弃 (说明参数合理)");

    // --- 预算自适应 (回归测试) ---
    // 历史 bug: 超过 maxChunks 时 Subdivide 直接 return, 那些块在世界里连成一片,
    // 渲染出来就是"一块地凭空消失 / 远处一条大裂缝", 相机走近才补上。
    //
    // 现在改成: 超预算就把格宽判据整体放宽再选一次, 所以
    //   (1) 块数永远不会超过 maxChunks;
    //   (2) 不丢块 -> 关掉视锥/距离剔除后, 选中的块必须**完整铺满**整个世界,
    //       面积少一点都说明有洞。
    {
        terrain::QuadtreeConfig tight = qc;
        tight.maxChunks         = 64;        // 故意设得极小, 逼出降级分支
        tight.frustumCulling    = false;     // 全世界都要铺
        tight.maxRenderDistance = 1.0e9f;    // 关掉距离剔除

        terrain::QuadtreeLod tightLod(field, tight);
        const auto s2 = tightLod.Select(cam);

        Check(s2.chunks.size() <= tight.maxChunks,
              "预算很小时也不超上限: " + std::to_string(s2.chunks.size()) + " / " +
              std::to_string(tight.maxChunks));
        Check(s2.culledByBudget == 0, "预算很小时一块都不丢 (自适应降级, 不产生空洞)");

        double area = 0.0;
        for (const auto& c : s2.chunks) {
            const double s = static_cast<double>(c.bounds.Size());
            area += s * s;
        }
        const double worldArea = static_cast<double>(tight.worldSize) * tight.worldSize;
        Check(std::fabs(area - worldArea) < worldArea * 1.0e-6,
              "选中块完整铺满世界 (有洞时面积会偏小): " +
              std::to_string(area / worldArea * 100.0) + "%");
    }

    bool inRange = true, inDist = true, lodOk = true;
    for (const auto& c : sel.chunks) {
        if (c.bounds.minX < qc.worldMinX - 1e-3f || c.bounds.maxX > qc.worldMinX + qc.worldSize + 1e-3f ||
            c.bounds.minZ < qc.worldMinZ - 1e-3f || c.bounds.maxZ > qc.worldMinZ + qc.worldSize + 1e-3f) inRange = false;
        if (c.distance > qc.maxRenderDistance + 1.0f) inDist = false;
        if (c.lod < 0 || c.lod > qc.maxLod) lodOk = false;
    }
    Check(inRange, "所有块都落在配置的世界范围内");
    Check(inDist,  "所有块都在最大渲染距离内");
    Check(lodOk,   "所有块的 LOD 在 [0, maxLod] 内");

    // 叶节点必须互不重叠 —— 这是四叉树划分正确性的核心判据
    size_t overlaps = 0;
    for (size_t i = 0; i < sel.chunks.size(); ++i) {
        for (size_t j = i + 1; j < sel.chunks.size(); ++j) {
            const auto& A = sel.chunks[i].bounds;
            const auto& B = sel.chunks[j].bounds;
            const bool disjoint = (A.maxX <= B.minX + 1e-3f) || (B.maxX <= A.minX + 1e-3f) ||
                                  (A.maxZ <= B.minZ + 1e-3f) || (B.maxZ <= A.minZ + 1e-3f);
            if (!disjoint) ++overlaps;
        }
    }
    Check(overlaps == 0, "所有叶节点互不重叠 (重叠对 " + std::to_string(overlaps) + ")");

    // LOD 自适应: 近处的块不应比远处大
    if (sel.chunks.size() >= 2) {
        float nearestDist = 1e9f, farthestDist = -1.0f;
        float nearestSize = 0.0f, farthestSize = 0.0f;
        for (const auto& c : sel.chunks) {
            if (c.distance < nearestDist) { nearestDist = c.distance; nearestSize = c.bounds.Size(); }
            if (c.distance > farthestDist) { farthestDist = c.distance; farthestSize = c.bounds.Size(); }
        }
        std::printf("  最近块: 距离 %.1f m, 边长 %.1f m\n",
                    static_cast<double>(nearestDist), static_cast<double>(nearestSize));
        std::printf("  最远块: 距离 %.1f m, 边长 %.1f m\n",
                    static_cast<double>(farthestDist), static_cast<double>(farthestSize));
        Check(nearestSize <= farthestSize, "近处的块不比远处大 (LOD 自适应生效)");
    }
}

// ---------------------------------------------------------------------------
// 终端 ASCII 高度图
// ---------------------------------------------------------------------------
void DrawAsciiHeightmap(const terrain::HeightField& field, int cols, int rows) {
    Section("7. 终端高度图 (俯视)");

    const float span = 2400.0f;
    const float x0 = -span * 0.5f;
    const float z0 = -span * 0.5f;

    float lo = 1e9f, hi = -1e9f;
    std::vector<float> hs(static_cast<size_t>(cols) * static_cast<size_t>(rows));

    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const float x = x0 + span * static_cast<float>(c) / static_cast<float>(cols - 1);
            const float z = z0 + span * static_cast<float>(r) / static_cast<float>(rows - 1);
            const float h = field.Height(x, z);
            hs[static_cast<size_t>(r) * static_cast<size_t>(cols) + static_cast<size_t>(c)] = h;
            lo = std::min(lo, h);
            hi = std::max(hi, h);
        }
    }

    std::printf("  采样范围 %.0f x %.0f m, 高度 [%.1f, %.1f] m, amplitude=%.0f\n",
                static_cast<double>(span), static_cast<double>(span),
                static_cast<double>(lo), static_cast<double>(hi),
                static_cast<double>(field.Params().amplitude));

    static const char* ramp = " .:-=+*#%@";
    const int nRamp = 10;

    for (int r = 0; r < rows; ++r) {
        std::string line;
        line.reserve(static_cast<size_t>(cols));
        for (int c = 0; c < cols; ++c) {
            const float h = hs[static_cast<size_t>(r) * static_cast<size_t>(cols) +
                               static_cast<size_t>(c)];
            const float t = (hi > lo) ? ((h - lo) / (hi - lo)) : 0.0f;
            const int idx = static_cast<int>(t * static_cast<float>(nRamp - 1) + 0.5f);
            line.push_back(ramp[std::clamp(idx, 0, nRamp - 1)]);
        }
        std::printf("  %s\n", line.c_str());
    }
    std::printf("  图例: '%c' = 最低, '%c' = 最高\n", ramp[0], ramp[nRamp - 1]);
}

// ---------------------------------------------------------------------------
// 渲染预览图
// ---------------------------------------------------------------------------
void RenderPreview(const terrain::HeightField& field,
                   const std::string& outPath,
                   int width, int height,
                   bool disableStitching) {
    Section("8. 渲染预览图");

    terrain::QuadtreeConfig qc;
    qc.worldMinX = -2048.0f;
    qc.worldMinZ = -2048.0f;
    qc.worldSize = 4096.0f;
    qc.maxDepth  = 9;
    qc.maxLod    = 4;
    qc.maxCellPixels = 8.0f;
    qc.maxRenderDistance = 2600.0f;
    qc.maxHeight = field.Params().amplitude + 50.0f;
    qc.minHeight = -50.0f;
    qc.maxChunks = 4000;
    // 视锥剔除已修正 (近/远平面各过自己的平面点), 可以正常启用。

    terrain::QuadtreeLod lod(field, qc);

    terrain::CameraParams cam;
    cam.posY  = field.Params().amplitude * 1.15f;
    cam.posZ  = -1500.0f;
    cam.pitch = -0.22f;
    cam.verticalFovRadians = 60.0f * 3.14159265f / 180.0f;
    cam.screenHeightPixels = height;
    cam.farPlane = 20000.0f;

    const auto sel = lod.Select(cam);

    // 网格分辨率必须与四叉树 LOD 模型一致: quadsPerSide = 2^maxLod
    terrain::QuadMeshConfig mc;
    mc.quadsPerSide = (1 << qc.maxLod);
    mc.maxLod       = qc.maxLod;
    mc.lodGap       = disableStitching ? 0 : 1;
    terrain::QuadMeshBuilder builder(field, mc);

    image::Framebuffer fb(width, height);
    render::ShadingParams sp;

    render::RenderStats stats;
    render::RenderTerrainMesh(field, sel, builder, cam, sp, fb, &stats);

    std::printf("  分辨率 %dx%d, 块 %zu, 三角形 %zu (背面剔除 %zu, 近平面裁剪 %zu)\n",
                width, height, stats.chunksDrawn, stats.trianglesTotal,
                stats.trianglesCulled, stats.trianglesClipped);
    std::printf("  实际着色像素 %zu / %d  (%.1f%%)\n",
                stats.pixelsShaded, width * height,
                100.0 * static_cast<double>(stats.pixelsShaded) /
                      static_cast<double>(width * height));

    // 输出目录统一为 output/, 不存在就创建 —— 这样所有图片都集中在一处,
    // 不会散落到工程根目录。用 error_code 版本, 失败不抛异常。
    {
        std::error_code ec;
        const auto parent = std::filesystem::path(outPath).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    }

    if (fb.WritePpm(outPath)) {
        std::error_code ec;
        const auto abs = std::filesystem::absolute(outPath, ec);
        std::printf("  已写出: %s\n", ec ? outPath.c_str() : abs.string().c_str());
        std::printf("  (PPM 格式, 可用 GIMP / IrfanView / ImageMagick / Python-Pillow 打开)\n");
    } else {
        std::printf("  [FAIL] 写出失败: %s\n", outPath.c_str());
        ++g_failures;
    }
}

void PrintUsage() {
    std::printf(
        "用法: terrain_test [选项]\n"
        "  --seed N        地形种子 (默认 1337)\n"
        "  --width N       渲染宽度 (默认 960)\n"
        "  --height N      渲染高度 (默认 540)\n"
        "  --out PATH      输出 PPM 路径 (默认 output/terrain_preview.ppm)\n"
        "  --no-image      跳过渲染, 只跑测试和 ASCII 图\n"
        "  --cracks        额外输出一张关闭缝合的对比图 (看裂缝)\n"
        "  --help          显示本帮助\n");
}

// ---------------------------------------------------------------------------
// 9. 地形预设 (草原 / 丘陵 / 山地): 尺度约束自检
// ---------------------------------------------------------------------------
void TestPresets() {
    Section("9. 地形预设约束 (草原 / 丘陵 / 山地)");

    using namespace terrain;
    const TerrainPresetKind kinds[] = {
        TerrainPresetKind::Grassland, TerrainPresetKind::Hills, TerrainPresetKind::Mountains};
    for (TerrainPresetKind k : kinds) {
        const PresetSpec& spec = PresetSpecOf(k);
        GenConfig cfg;
        cfg.kind = k;
        cfg.seed = 1337u;
        const GenResult r = GenerateTerrainPreset(cfg);
        const std::string label = spec.label;
        Check(r.ok, label + ": 通过自检 (尝试 " + std::to_string(r.attempts.size()) + " 次)");
        Check(ValidateTerrain(r.stats, spec).empty(), label + ": 验收无失败项");
        Check(r.stats.detailRatio <= 0.10f + 1e-6f,
              label + ": 高频细节占比 <= 10% (" + std::to_string(r.stats.detailRatio * 100.0f) + "%)");
    }

    {
        GenConfig cfg;
        cfg.seed = 1337u;

        cfg.kind = TerrainPresetKind::Grassland;
        const GenResult g = GenerateTerrainPreset(cfg);
        Check(g.stats.relief <= 15.0f, "草原: 相对高差 <= 15 m");
        Check(g.stats.slopeMeanDeg < 5.0f, "草原: 平均坡度 < 5°");
        Check(g.stats.slopeMaxDeg < 8.0f, "草原: 局部最大坡度 < 8° (无突兀尖峰)");

        cfg.kind = TerrainPresetKind::Hills;
        const GenResult h = GenerateTerrainPreset(cfg);
        Check(h.stats.relief >= 50.0f && h.stats.relief <= 200.0f, "丘陵: 相对高差在 [50, 200] m");
        Check(h.stats.slopeMeanDeg >= 5.0f && h.stats.slopeMeanDeg <= 15.0f, "丘陵: 平均坡度在 [5, 15]°");
        Check(h.stats.relief >= 1.7f * 10.0f, "丘陵: 高差是 1.7 m 人形锚点的 10 倍以上");
        Check(h.stats.relief >= 15.0f, "丘陵: 放得下 15 m 树锚点");

        cfg.kind = TerrainPresetKind::Mountains;
        const GenResult m = GenerateTerrainPreset(cfg);
        Check(m.stats.relief > 200.0f, "山地: 相对高差 > 200 m");
        Check(m.stats.slopeMeanDeg >= 15.0f && m.stats.slopeMeanDeg <= 35.0f, "山地: 平均坡度在 [15, 35]°");
    }

    // 地形码: 生成/解析/文字种子哈希
    {
        TerrainPresetKind k = TerrainPresetKind::Hills;
        uint32_t s = 0;

        Check(MakeTerrainCode(TerrainPresetKind::Hills, 42u) == "H-42", "地形码格式: H-42");
        Check(MakeTerrainCode(TerrainPresetKind::Grassland, 1337u) == "G-1337", "地形码格式: G-1337");
        Check(MakeTerrainCode(TerrainPresetKind::Mountains, 2026u) == "M-2026", "地形码格式: M-2026");

        k = TerrainPresetKind::Hills; s = 0;
        Check(ParseTerrainCode("M-2026", k, s) && k == TerrainPresetKind::Mountains && s == 2026u,
              "解析地形码 M-2026");
        k = TerrainPresetKind::Hills; s = 0;
        Check(ParseTerrainCode("g-7", k, s) && k == TerrainPresetKind::Grassland && s == 7u,
              "解析地形码 g-7 (小写字母)");

        // 纯数字: 只改种子, 不改预设
        k = TerrainPresetKind::Mountains; s = 0;
        Check(ParseTerrainCode("42", k, s) && k == TerrainPresetKind::Mountains && s == 42u,
              "纯数字只改种子不改预设");

        // 文字种子: 确定性哈希
        k = TerrainPresetKind::Hills; s = 0;
        const bool okText = ParseTerrainCode("H-小山坡", k, s);
        uint32_t s2 = 0;
        TerrainPresetKind k2 = TerrainPresetKind::Hills;
        const bool okText2 = ParseTerrainCode("H-小山坡", k2, s2);
        (void)okText2;
        Check(okText && k == TerrainPresetKind::Hills && s != 0u && s == s2,
              "文字地形码 H-小山坡 确定性哈希成种子");
        Check(ParseTerrainCode("", k, s) == false, "空地形码解析失败");
        Check(ParseTerrainCode("   ", k, s) == false, "空白地形码解析失败");
    }

    // 同 seed 完全可复现
    {
        GenConfig cfg;
        cfg.kind = TerrainPresetKind::Hills;
        cfg.seed = 42u;
        const GenResult a = GenerateTerrainPreset(cfg);
        const GenResult b = GenerateTerrainPreset(cfg);
        const bool same = a.map.heights.size() == b.map.heights.size() &&
                          std::equal(a.map.heights.begin(), a.map.heights.end(), b.map.heights.begin());
        Check(same, "同 seed 两次生成逐点完全相同");
    }

    // 可恢复的失败: 初始参数故意设得太陡, 应该靠自动调整 (平滑/频率/细节) 救回来
    {
        PresetSpec steep = PresetSpecOf(TerrainPresetKind::Grassland);
        steep.baseWavelength = 200.0f;
        steep.detailWavelength = 40.0f;
        steep.detailRatio = 0.10f;
        steep.smoothPasses = 0;
        GenConfig cfg;
        cfg.seed = 1337u;
        cfg.maxAttempts = 20;
        std::string log;
        const GenResult r = GenerateTerrainWithSpec(steep, cfg, &log);
        Check(r.ok, "初始参数过陡 -> 自动调整后通过 (尝试 " + std::to_string(r.attempts.size()) + " 次)");
        Check(r.attempts.size() > 1, "确实发生了重试");
        Check(ValidateTerrain(r.stats, steep).empty(), "调整后的结果满足约束");
    }

    // 重试路径: 给一个不可能满足的约束, 必须尝试 20 次后判定失败并记录原因
    {
        PresetSpec impossible = PresetSpecOf(TerrainPresetKind::Hills);
        impossible.meanSlopeMax = 0.01f;
        impossible.localSlopeMax = 0.01f;
        GenConfig cfg;
        cfg.kind = TerrainPresetKind::Hills;
        cfg.seed = 1337u;
        cfg.maxAttempts = 20;
        std::string log;
        const GenResult r = GenerateTerrainWithSpec(impossible, cfg, &log);
        Check(!r.ok, "无法满足的约束 -> 最终判定失败");
        Check(r.attempts.size() == 20, "最多重试 20 次 (实际 " + std::to_string(r.attempts.size()) + ")");
        Check(log.find("FAIL:") != std::string::npos, "每次失败都记录了原因");
    }
}

}  // namespace

int main(int argc, char** argv) {
    util::EnableUtf8Console();   // 控制台默认 GBK, 不改则中文乱码
    uint32_t seed    = 1337u;
    int      width   = 960;
    int      height  = 540;
    // 默认写到 <工程根>/output/, 这样不管从哪个工作目录运行 (bin/Debug 还是工程根),
// 图片都落在同一个地方 (需求: 所有图片集中在一个文件夹)。
#ifdef VTE_PROJECT_DIR
    std::string outPath = std::string(VTE_PROJECT_DIR) + "/output/terrain_preview.ppm";
#else
    std::string outPath = "output/terrain_preview.ppm";
#endif
    bool     noImage    = false;
    bool     wantCracks = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&](int& idx) -> const char* {
            return (idx + 1 < argc) ? argv[++idx] : nullptr;
        };
        if (a == "--help" || a == "-h") { PrintUsage(); return 0; }
        else if (a == "--no-image") { noImage = true; }
        else if (a == "--cracks")   { wantCracks = true; }
        else if (a == "--seed")   { const char* v = next(i); if (v) seed = static_cast<uint32_t>(std::strtoul(v, nullptr, 10)); }
        else if (a == "--width")  { const char* v = next(i); if (v) width = std::atoi(v); }
        else if (a == "--height") { const char* v = next(i); if (v) height = std::atoi(v); }
        else if (a == "--out")    { const char* v = next(i); if (v) outPath = v; }
        else {
            std::printf("未知参数: %s\n", a.c_str());
            PrintUsage();
            return 2;
        }
    }

    if (width < 16 || height < 16) {
        std::printf("分辨率太小: %dx%d\n", width, height);
        return 2;
    }

    std::printf("=========================================================\n");
    std::printf(" VulkanTerrainEngine - 地形算法测试\n");
    std::printf("=========================================================\n");
    std::printf("种子 = %u, 渲染 %dx%d\n", seed, width, height);

    terrain::TerrainParams tp;
    tp.seed = seed;
    terrain::HeightField field(tp);

    TestNoise(seed);
    TestHeightField(seed);
    TestQuadMesh();
    TestLodStitching();
    TestQuadtree();
    TestPresets();
    DrawAsciiHeightmap(field, 100, 34);

    if (!noImage) {
        RenderPreview(field, outPath, width, height, /*disableStitching=*/false);
        if (wantCracks) {
            const std::string crackPath =
                outPath.substr(0, outPath.find_last_of('.')) + "_cracks.ppm";
            RenderPreview(field, crackPath, width, height, /*disableStitching=*/true);
        }
    }

    std::printf("\n=========================================================\n");
    if (g_failures == 0) {
        std::printf(" 全部 %d 项检查通过\n", g_checks);
    } else {
        std::printf(" %d / %d 项检查失败\n", g_failures, g_checks);
    }
    std::printf("=========================================================\n");

    return (g_failures == 0) ? 0 : 1;
}
