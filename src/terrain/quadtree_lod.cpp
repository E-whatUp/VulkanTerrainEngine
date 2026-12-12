#include <vte/terrain/quadtree_lod.h>

#include <algorithm>
#include <cmath>

namespace vte::terrain {
namespace {

/// 估算误差时, 每个块内部取多少个探针点来扫描真实地形。
/// 只用于**找出最大偏差**, 不参与重建。
constexpr int kProbeGrid = 8;

[[nodiscard]] float Length3(float x, float y, float z) noexcept {
    return std::sqrt(x * x + y * y + z * z);
}

/// AABB 与视锥相交测试。
/// 取"沿平面法线最远"的角 (正顶点), 若它都在平面外侧, 整个 AABB 就在外侧。
[[nodiscard]] bool AabbInsideFrustum(const float planes[6][4], const ChunkBounds& b,
                                     float yMin, float yMax) noexcept {
    for (int i = 0; i < 6; ++i) {
        const float a  = planes[i][0];
        const float bb = planes[i][1];
        const float c  = planes[i][2];
        const float d  = planes[i][3];

        const float px = (a  >= 0.0f) ? b.maxX : b.minX;
        const float py = (bb >= 0.0f) ? yMax   : yMin;
        const float pz = (c  >= 0.0f) ? b.maxZ : b.minZ;

        if (a * px + bb * py + c * pz + d < 0.0f) return false;
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// 视锥平面
// ---------------------------------------------------------------------------

void BuildFrustumPlanes(const CameraParams& camera, float outPlanes[6][4]) noexcept {
    const float cy = std::cos(camera.yaw);
    const float sy = std::sin(camera.yaw);
    const float cp = std::cos(camera.pitch);
    const float sp = std::sin(camera.pitch);

    const float fx = sy * cp;
    const float fy = sp;
    const float fz = cy * cp;

    // right = normalize(forward × worldUp), worldUp = (0,1,0)
    // 交叉积 (fx,fy,fz) × (0,1,0) = (-fz, 0, fx)
    float rx = -fz;
    const float ry = 0.0f;
    float rz =  fx;
    const float rlen = Length3(rx, ry, rz);
    if (rlen > 1e-6f) { rx /= rlen; rz /= rlen; }
    else              { rx = 1.0f;  rz = 0.0f;  }

    // up = right × forward
    const float ux = ry * fz - rz * fy;
    const float uy = rz * fx - rx * fz;
    const float uz = rx * fy - ry * fx;

    const float tanHalfV = std::tan(camera.verticalFovRadians * 0.5f);
    const float tanHalfH = tanHalfV * (16.0f / 9.0f);

    const float px = camera.posX;
    const float py = camera.posY;
    const float pz = camera.posZ;

    const auto setPlane = [&](int i, float nx, float ny, float nz,
                              float qx, float qy, float qz) {
        const float len = Length3(nx, ny, nz);
        if (len < 1e-9f) {
            outPlanes[i][0] = outPlanes[i][1] = outPlanes[i][2] = outPlanes[i][3] = 0.0f;
            return;
        }
        const float ax = nx / len;
        const float ay = ny / len;
        const float az = nz / len;
        outPlanes[i][0] = ax;
        outPlanes[i][1] = ay;
        outPlanes[i][2] = az;
        // 平面过点 q: n·q + d = 0  =>  d = -(n·q)
        outPlanes[i][3] = -(ax * qx + ay * qy + az * qz);
    };

    // 相机位置, 以及"沿 forward 走 near/far 距离"的两个点。
    const float nearX = px + fx * camera.nearPlane;
    const float nearY = py + fy * camera.nearPlane;
    const float nearZ = pz + fz * camera.nearPlane;
    const float farX  = px + fx * camera.farPlane;
    const float farY  = py + fy * camera.farPlane;
    const float farZ  = pz + fz * camera.farPlane;

    // ---------------------------------------------------------------------
    // 六个面。每个面用"法线 + 平面上一点"构造, 避免在 d 里手写偏移量。
    //
    // 【重要】近/远平面必须各自过**各自的平面点**, 不能都过相机。
    // 早期版本对远近平面都用 d = -(n·camPos), 等于把两个面都放在相机上;
    // 远平面法线是 -forward, 于是"内侧"变成了相机**背后** ——
    // 结果把所有前方块全部剔除, 只留下背后的块。
    // 实测症状: 前方块 0 / 后方块 48。
    // ---------------------------------------------------------------------
    setPlane(0,  fx,  fy,  fz,  nearX, nearY, nearZ);   // 近: 过 cam+near*forward
    setPlane(1, -fx, -fy, -fz,  farX,  farY,  farZ );   // 远: 过 cam+far *forward

    // 四个侧面都过相机。
    //
    // 顶面法线推导: 要求 n·forward > 0 (轴上点在锥内)、n·up < 0 (轴上方点在锥外),
    // 于是 n ∝ forward*tan(θ) - up。
    // (曾错写成 forward - up*tan(θ), 把 tan 乘到了轴上, 视锥整个歪掉。)
    setPlane(2, fx * tanHalfV - ux, fy * tanHalfV - uy, fz * tanHalfV - uz, px, py, pz);  // 上
    setPlane(3, fx * tanHalfV + ux, fy * tanHalfV + uy, fz * tanHalfV + uz, px, py, pz);  // 下
    setPlane(4, fx * tanHalfH - rx, fy * tanHalfH - ry, fz * tanHalfH - rz, px, py, pz);  // 右
    setPlane(5, fx * tanHalfH + rx, fy * tanHalfH + ry, fz * tanHalfH + rz, px, py, pz);  // 左
}

// ---------------------------------------------------------------------------
// QuadtreeLod
// ---------------------------------------------------------------------------

QuadtreeLod::QuadtreeLod(const HeightField& heightField, const QuadtreeConfig& config)
    : field_(heightField), config_(config) {}

int QuadtreeLod::LodForDepth(uint32_t depth) const noexcept {
    // 见头文件注释: LOD 随深度线性提升, 使采样间距逐层减半。
    const int d    = static_cast<int>(std::min<uint32_t>(depth, config_.maxDepth));
    const int maxD = static_cast<int>(config_.maxDepth);
    const int lod  = config_.maxLod - (maxD - d);
    return std::clamp(lod, 0, config_.maxLod);
}

int QuadtreeLod::SamplesPerSide(int lod) const noexcept {
    const int l = std::clamp(lod, 0, config_.maxLod);
    return 2 << l;   // 2 * 2^lod
}

float QuadtreeLod::CellSize(uint32_t depth, int lod) const noexcept {
    const float chunkLen = config_.worldSize / std::exp2(static_cast<float>(depth));
    const int   quads    = SamplesPerSide(lod) - 1;
    return chunkLen / static_cast<float>(std::max(1, quads));
}

float QuadtreeLod::EstimateGeometricError(const ChunkBounds& bounds, int lod) const {
    // -----------------------------------------------------------------------
    // 把"用该 LOD 的双线性重建"与"真实地形"比较, 取最大偏差。
    //
    // 这是 mipmap 意义上的"细节损失": 采样越粗, 丢掉的高频越多。
    // 平坦处重建几乎无误差 -> 自然停止细分; 山区误差大 -> 继续细分。
    // 地形自适应能力就来自这里。
    //
    // 用双线性而非"取最近采样点": 渲染时的三角形插值本质上就是分片线性,
    // 双线性重建才真实反映 GPU 会画出的曲面。取最近点会高估误差。
    // -----------------------------------------------------------------------
    const int n = SamplesPerSide(lod);
    const int gridN = n + 1;
    const float chunkLen = bounds.Size();
    const float spacing  = chunkLen / static_cast<float>(n);

    if (gridN > 2048) return 0.0f;   // 保护: 不该出现, 但防止内存意外

    std::vector<float> grid(static_cast<size_t>(gridN) * static_cast<size_t>(gridN));
    for (int j = 0; j < gridN; ++j) {
        const float z = bounds.minZ + static_cast<float>(j) * spacing;
        for (int i = 0; i < gridN; ++i) {
            const float x = bounds.minX + static_cast<float>(i) * spacing;
            grid[static_cast<size_t>(j) * static_cast<size_t>(gridN) + static_cast<size_t>(i)] =
                field_.Height(x, z);
        }
    }

    const auto bilinear = [&](float localX, float localZ) -> float {
        const float gx = localX / spacing;
        const float gz = localZ / spacing;
        int i0 = static_cast<int>(std::floor(gx));
        int j0 = static_cast<int>(std::floor(gz));
        i0 = std::clamp(i0, 0, gridN - 2);
        j0 = std::clamp(j0, 0, gridN - 2);
        const float tx = std::clamp(gx - static_cast<float>(i0), 0.0f, 1.0f);
        const float tz = std::clamp(gz - static_cast<float>(j0), 0.0f, 1.0f);

        const auto at = [&](int i, int j) -> float {
            return grid[static_cast<size_t>(j) * static_cast<size_t>(gridN) + static_cast<size_t>(i)];
        };
        const float h00 = at(i0,     j0    );
        const float h10 = at(i0 + 1, j0    );
        const float h01 = at(i0,     j0 + 1);
        const float h11 = at(i0 + 1, j0 + 1);
        const float a = h00 + (h10 - h00) * tx;
        const float b = h01 + (h11 - h01) * tx;
        return a + (b - a) * tz;
    };

    float maxErr = 0.0f;
    for (int j = 0; j <= kProbeGrid; ++j) {
        const float lz = chunkLen * static_cast<float>(j) / static_cast<float>(kProbeGrid);
        for (int i = 0; i <= kProbeGrid; ++i) {
            const float lx = chunkLen * static_cast<float>(i) / static_cast<float>(kProbeGrid);
            const float truth  = field_.Height(bounds.minX + lx, bounds.minZ + lz);
            const float approx = bilinear(lx, lz);
            maxErr = std::max(maxErr, std::fabs(truth - approx));
        }
    }
    return maxErr;
}

void QuadtreeLod::Subdivide(const ChunkBounds& bounds,
                            uint32_t depth,
                            const CameraParams& camera,
                            const float planes[6][4],
                            LodSelection& out,
                            float cellPixelLimit) const {
    out.quadtreeNodesVisited++;

    const float size = bounds.Size();

    // ---------------- 距离剔除 ----------------
    const float dx = bounds.CenterX() - camera.posX;
    const float dz = bounds.CenterZ() - camera.posZ;
    const float centerDist = std::sqrt(dx * dx + dz * dz);
    const float nearest = std::max(0.0f, centerDist - size * 0.70710678f);

    if (nearest > config_.maxRenderDistance) {
        out.culledByDistance++;
        return;
    }

    // ---------------- 视锥剔除 ----------------
    if (config_.frustumCulling &&
        !AabbInsideFrustum(planes, bounds, config_.minHeight, config_.maxHeight)) {
        out.culledByFrustum++;
        return;
    }

    // ---------------- 本深度可用的 LOD 与格宽 ----------------
    const int   lod  = LodForDepth(depth);
    const float cell = CellSize(depth, lod);

    const float halfScreen = static_cast<float>(camera.screenHeightPixels) * 0.5f;
    const float tanHalf    = std::tan(camera.verticalFovRadians * 0.5f);
    const float safeDist   = std::max(nearest, 1.0f);
    const float projScale  = halfScreen / (tanHalf * safeDist);

    // ---------------- 判据一: 屏幕空间格宽 ----------------
    // "这个格子投到屏幕上有多少像素"。直接控制视觉密度, 且自动适配分辨率/fov。
    const bool cellOk = (cell * projScale <= cellPixelLimit);

    // ---------------- 判据二: 投影后的几何误差 ----------------
    // 让地形自适应生效: 平坦区域误差≈0, 即使格子偏大也允许停止细分。
    float geoError = 0.0f;
    bool  errorOk  = true;
    if (config_.screenErrorThresholdPixels > 0.0f) {
        geoError = EstimateGeometricError(bounds, lod);
        errorOk  = (geoError * projScale <= config_.screenErrorThresholdPixels);
    }

    const bool acceptable = cellOk && errorOk;

    // 统计哪条判据在阻止收敛 —— 调参时必须能看到这个, 否则只能瞎试。
    if (!acceptable) {
        if (!cellOk)  out.subdividedByCell++;
        if (!errorOk) out.subdividedByError++;
    }

    if (!acceptable && depth < config_.maxDepth) {
        const float midX = (bounds.minX + bounds.maxX) * 0.5f;
        const float midZ = (bounds.minZ + bounds.maxZ) * 0.5f;
        const uint32_t childDepth = depth + 1;

        Subdivide({bounds.minX, bounds.minZ, midX,         midZ        }, childDepth, camera, planes, out, cellPixelLimit);
        Subdivide({midX,        bounds.minZ, bounds.maxX,  midZ        }, childDepth, camera, planes, out, cellPixelLimit);
        Subdivide({bounds.minX, midZ,        midX,         bounds.maxZ }, childDepth, camera, planes, out, cellPixelLimit);
        Subdivide({midX,        midZ,        bounds.maxX,  bounds.maxZ }, childDepth, camera, planes, out, cellPixelLimit);
        return;
    }

    // ---------------- 成为叶节点 ----------------
    // 可能是"达标", 也可能是"到达 maxDepth 被迫停止"。后者说明该处画质
    // 达不到设定阈值 —— 这是 maxDepth/maxLod 的硬性限制, 不是 bug。
    if (out.chunks.size() >= config_.maxChunks) {
        out.culledByBudget++;
        return;
    }

    ChunkLodInfo info;
    info.bounds   = bounds;
    info.lod      = lod;
    info.depth    = depth;
    info.error    = geoError;
    info.distance = nearest;
    out.chunks.push_back(info);

    if (static_cast<size_t>(lod) >= out.chunksPerLod.size()) {
        out.chunksPerLod.resize(static_cast<size_t>(lod) + 1, 0);
    }
    out.chunksPerLod[static_cast<size_t>(lod)]++;
}

LodSelection QuadtreeLod::Select(const CameraParams& camera) const {
    float planes[6][4];
    BuildFrustumPlanes(camera, planes);

    const ChunkBounds root{
        config_.worldMinX,
        config_.worldMinZ,
        config_.worldMinX + config_.worldSize,
        config_.worldMinZ + config_.worldSize,
    };

    // 【为什么要重试】
    //   maxChunks 是硬上限。以前超了就直接"丢掉后面所有块" (Subdivide 里 return),
    //   那些块在世界里连成一片 —— 表现为和块边界对齐的**大洞**:
    //   远处一条大裂缝 / 一大块地没了, 等相机走近、四叉树重新选块才补上。
    //
    //   现在的做法: 一旦发现丢块, 就把"格宽判据"整体放宽一档再选一遍。
    //   放宽会**统一降低细节**: 远处先变成几百米的粗块, 再不够连近处也变粗,
    //   块数随之快速下降 (阈值越大, 叶子节点越浅)。放大到极限时整个世界
    //   只剩根节点 1 块, 所以这个循环一定会收敛, 绝不会再留洞。
    //   代价是画面整体粗一点 —— 但这是"预算不够"时唯一正确的取舍。
    LodSelection out;
    float cellLimit = config_.maxCellPixels;

    for (int attempt = 0; ; ++attempt) {
        out = LodSelection{};
        out.chunks.reserve(1024);
        out.chunksPerLod.resize(static_cast<size_t>(config_.maxLod) + 1, 0);

        Subdivide(root, 0, camera, planes, out, cellLimit);

        if (out.culledByBudget == 0) break;
        if (attempt >= 40) break;   // 理论上到不了; 兜底防止死循环
        cellLimit *= 1.6f;
    }

    // 按距离从近到远排序: 便于以后做流式加载优先级, 也让输出确定 (利于测试)。
    std::sort(out.chunks.begin(), out.chunks.end(),
              [](const ChunkLodInfo& a, const ChunkLodInfo& b) {
                  return a.distance < b.distance;
              });

    return out;
}

}  // namespace vte::terrain
