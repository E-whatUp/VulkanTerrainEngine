#include <vte/terrain/quad_mesh.h>

#include <algorithm>
#include <cmath>

namespace vte::terrain {
namespace {

/// 整数格点坐标 -> 顶点索引。用来去重。
struct GridKey {
    int32_t x;
    int32_t z;

    bool operator==(const GridKey& o) const noexcept { return x == o.x && z == o.z; }
};

struct GridKeyHash {
    size_t operator()(const GridKey& k) const noexcept {
        // 混合两个 32 位整数。乘上大奇数再异或是最常用的做法。
        const uint64_t a = static_cast<uint32_t>(k.x);
        const uint64_t b = static_cast<uint32_t>(k.z);
        uint64_t h = a * 0x9E3779B97F4A7C15ull ^ (b + 0x165667B19E3779F9ull + (a << 6) + (a >> 2));
        h ^= h >> 33;
        h *= 0xFF51AFD7ED558CCDull;
        h ^= h >> 33;
        return static_cast<size_t>(h);
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// QuadMeshBuilder
// ---------------------------------------------------------------------------

QuadMeshBuilder::QuadMeshBuilder(const HeightField& field, const QuadMeshConfig& config)
    : field_(field), config_(config) {}

bool QuadMeshBuilder::IsPowerOfTwo(int v) noexcept {
    return v > 0 && ((v & (v - 1)) == 0);
}

int QuadMeshBuilder::QuadsPerSideForLod(int lod) const noexcept {
    // 本块 lod L 的每边四边形数 = 最细分辨率 >> (maxLod - L)
    //   maxLod=4, quadsPerSide=16:
    //     L=4 -> 16   L=3 -> 8   L=2 -> 4   L=1 -> 2   L=0 -> 1
    const int clamped = std::clamp(lod, 0, config_.maxLod);
    const int shift   = config_.maxLod - clamped;
    return std::max(1, config_.quadsPerSide >> shift);
}

int QuadMeshBuilder::GridSizeForLod(int lod) const noexcept {
    // 本块网格的每边**格数** (不是顶点数), 也就是 QuadsPerSideForLod。
    // 单独抽出来是为了让"建网格"和"发射格子"两处必然用同一个值 ——
    // 之前用 stride 做间接映射, 结果两处取值不一致, 导致顶点按细网格铺开
    // 却按粗网格发射, 出现 9 个边顶点配 4 个四边形的矛盾。
    return QuadsPerSideForLod(lod);
}

int QuadMeshBuilder::EdgeStep(int myLod, int neighborLod) const noexcept {
    // -----------------------------------------------------------------------
    // 一个块该按什么密度切自己的一条边?
    //
    // 答案是: **按邻居的密度**(取两者较细的那个)。
    //   * 邻居更细 (neighborLod > myLod): 我们这条边必须加密到邻居的密度,
    //     否则我们这一侧是粗边、邻居是细边, 邻居的中间顶点落在我们的直边上
    //     -> T 型接缝。
    //   * 邻居更粗 (neighborLod < myLod): 我们自己已经比邻居细了, 保持自身
    //     密度即可; "跳过中间顶点"是由**邻居**那一侧去做的。
    //   * 没有邻居 / 关闭缝合: 用自身密度。
    //
    // 于是两块对同一条共享边的采样密度必然相同, 顶点逐位重合 -> 无缝。
    //
    // 返回值以"本块最细网格 (lod = maxLod) 的格子"为单位:
    //   step = 1 表示不跳点。
    // -----------------------------------------------------------------------
    if (neighborLod < 0 || config_.lodGap <= 0) return 1;

    // 采样密度取较细的一侧 (邻居比我们粗时就用我们自己)。
    const int density = std::max(myLod, neighborLod);

    const int myQuads  = QuadsPerSideForLod(myLod);
    const int denQuads = QuadsPerSideForLod(density);   // density 的每边四边形数

    // density 的格宽 = (myQuads / denQuads) 个本块格子
    const int step = std::max(1, myQuads / std::max(1, denQuads));
    return step;
}

void QuadMeshBuilder::ComputeEdgeSegments(int lod, const NeighborLods& neighbors,
                                          int outSegments[4]) const {
    const int n = QuadsPerSideForLod(lod);
    const int neighborLods[4] = {neighbors.south, neighbors.east, neighbors.north, neighbors.west};

    for (int e = 0; e < 4; ++e) {
        const int nl = neighborLods[e];
        if (nl < 0 || config_.lodGap <= 0) {
            outSegments[e] = n;
            continue;
        }
        const int step = EdgeStep(lod, nl);
        outSegments[e] = std::max(1, n / step);
    }
}

bool QuadMeshBuilder::Build(const ChunkBounds& bounds,
                            int lod,
                            const NeighborLods& neighbors,
                            Mesh& out) const {
    out.Clear();

    // 本块网格的每边格数, 只由 lod 决定:
    //   lod=0 -> 1   lod=1 -> 2   lod=2 -> 4   lod=3 -> 8   lod=4 -> 16
    const int n = GridSizeForLod(lod);
    if (n <= 0) return false;

    const float size = bounds.Size();
    if (size <= 0.0f) return false;

    const float minX = bounds.minX;
    const float minZ = bounds.minZ;

    // -----------------------------------------------------------------------
    // 缝合密度: 邻居更细时, 本块这条边要加密到邻居的密度。
    //   m = 邻居每边格数 / 本块每边格数   (1 = 不加密)
    // -----------------------------------------------------------------------
    const auto densityRatio = [&](int neighborLod) -> int {
        if (neighborLod <= lod || config_.lodGap <= 0) return 1;
        return std::max(1, QuadsPerSideForLod(neighborLod) / n);
    };

    const int mSouth = densityRatio(neighbors.south);
    const int mEast  = densityRatio(neighbors.east);
    const int mNorth = densityRatio(neighbors.north);
    const int mWest  = densityRatio(neighbors.west);

    // -----------------------------------------------------------------------
    // 【坐标刻度】所有格坐标统一放大 mMax 倍, 让"一个格子的 1/mMax"也是整数。
    //
    //   格坐标范围  0 .. G,   G = n * mMax
    //   第 k 个格子的边界       = k * mMax
    //   加密到 m 段的子格坐标   = k*mMax + s*(mMax/m)
    //
    // 早期版本直接用 0..n 的整数坐标做加密, 加密点算出来是半格 (0.5),
    // 越界被静默丢弃 —— 表现就是"缝合完全没生效", 共享边仍是粗密度。
    // -----------------------------------------------------------------------
    const int mMax = std::max({mSouth, mEast, mNorth, mWest, 1});
    const int G    = n * mMax;

    const auto worldOf = [&](int g) {
        return static_cast<float>(g) / static_cast<float>(G);
    };

    std::unordered_map<GridKey, uint32_t, GridKeyHash> indexMap;
    indexMap.reserve(static_cast<size_t>(G + 1) * static_cast<size_t>(G + 1));

    // 在格点 (gx, gz) 处建顶点 (已存在则复用)。
    const auto AddAt = [&](int32_t gx, int32_t gz) -> bool {
        if (gx < 0 || gz < 0 || gx > G || gz > G) return false;

        const GridKey key{gx, gz};
        if (indexMap.find(key) != indexMap.end()) return true;
        if (out.vertices.size() >= config_.maxVertices) return false;

        float sx = minX + worldOf(gx) * size;
        float sz = minZ + worldOf(gz) * size;

        if (!bounds.ContainsXZ(sx, sz)) {
            if (!config_.clampToField) return false;
            sx = std::clamp(sx, bounds.minX, bounds.maxX);
            sz = std::clamp(sz, bounds.minZ, bounds.maxZ);
        }

        const float h = field_.Height(sx, sz);

        // 法线: 中心差分, 步长取本块一个逻辑格子 (size/n)。
        float dydx = 0.0f;
        float dydz = 0.0f;
        field_.Gradient(sx, sz, size / static_cast<float>(n), dydx, dydz);

        float nx = -dydx;
        float ny = 1.0f;
        float nz = -dydz;
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-9f) { nx /= len; ny /= len; nz /= len; }
        else             { nx = 0.0f; ny = 1.0f; nz = 0.0f; }

        Vertex v;
        v.px = sx; v.py = h; v.pz = sz;
        v.nx = nx; v.ny = ny; v.nz = nz;
        v.u  = worldOf(gx);
        v.v  = worldOf(gz);

        const uint32_t idx = static_cast<uint32_t>(out.vertices.size());
        out.vertices.push_back(v);
        indexMap.emplace(key, idx);
        return true;
    };

    const auto indexAt = [&](int32_t gx, int32_t gz) -> uint32_t {
        const GridKey key{gx, gz};
        const auto it = indexMap.find(key);
        return (it == indexMap.end()) ? UINT32_MAX : it->second;
    };

    // -----------------------------------------------------------------------
    // 1) 基础网格: (n+1)^2 个顶点, 间隔 mMax 个格坐标单位。
    // -----------------------------------------------------------------------
    for (int kz = 0; kz <= n; ++kz) {
        for (int kx = 0; kx <= n; ++kx) {
            if (!AddAt(kx * mMax, kz * mMax)) return false;
        }
    }

    // -----------------------------------------------------------------------
    // 2) 边界加密: 在被加密的边上按邻居密度插入中间点。
    // -----------------------------------------------------------------------
    const auto densify = [&](int m, int32_t fixed, bool alongX) {
        if (m <= 1) return;
        const int32_t step = std::max(1, mMax / m);
        for (int32_t g = 0; g <= G; g += step) {
            AddAt(alongX ? g : fixed, alongX ? fixed : g);
        }
    };
    densify(mSouth, 0, true);    // 南: z = 0
    densify(mNorth, G, true);    // 北: z = G
    densify(mWest,  0, false);   // 西: x = 0
    densify(mEast,  G, false);   // 东: x = G

    // -----------------------------------------------------------------------
    // 3) 发射几何
    //
    //    内部格子: 发射四边形 (四边形优先)。
    //    贴着实密边的格子: 把加密后的边细分入多边形, 再扇形三角化 ——
    //    这就是 LOD 过渡带。两侧共享完全相同的边顶点, 因此没有 T 型接缝。
    // -----------------------------------------------------------------------
    for (int kz = 0; kz < n; ++kz) {
        for (int kx = 0; kx < n; ++kx) {
            const int32_t x0 = kx * mMax, x1 = (kx + 1) * mMax;
            const int32_t z0 = kz * mMax, z1 = (kz + 1) * mMax;

            const bool densS = (kz == 0)     && (mSouth > 1);
            const bool densN = (kz == n - 1) && (mNorth > 1);
            const bool densW = (kx == 0)     && (mWest  > 1);
            const bool densE = (kx == n - 1) && (mEast  > 1);

            if (!densS && !densN && !densW && !densE) {
                const uint32_t i00 = indexAt(x0, z0), i10 = indexAt(x1, z0);
                const uint32_t i11 = indexAt(x1, z1), i01 = indexAt(x0, z1);
                if (i00 == UINT32_MAX || i10 == UINT32_MAX ||
                    i11 == UINT32_MAX || i01 == UINT32_MAX) continue;

                // 【绕序约定】从 +Y 俯视时必须是逆时针 (CCW), 这样几何法线指向 +Y,
                // 与顶点法线 (由高度场梯度算出的 +Y 方向) 一致。
                //
                // 判断依据: (i01-i00) × (i11-i00) = (0, dz*dx, 0), y 分量为正。
                // 如果按 (i00,i10,i11) 的顺序, 叉积是 (0, -dz*dx, 0) —— 法线朝下,
                // 会被 Vulkan 的背面剔除当成背面。所以顺序是 i01 / i11 / i10。
                out.quads.push_back(i00); out.quads.push_back(i01);
                out.quads.push_back(i11); out.quads.push_back(i10);

                // 线框: 只画四边形的 4 条边, **跳掉对角线** (i00-i11)。
                out.lines.push_back(i00); out.lines.push_back(i01);
                out.lines.push_back(i01); out.lines.push_back(i11);
                out.lines.push_back(i11); out.lines.push_back(i10);
                out.lines.push_back(i10); out.lines.push_back(i00);

                out.triangles.push_back(i00); out.triangles.push_back(i01); out.triangles.push_back(i11);
                out.triangles.push_back(i00); out.triangles.push_back(i11); out.triangles.push_back(i10);
                continue;
            }

            const int32_t stepS = densS ? (mMax / mSouth) : mMax;
            const int32_t stepN = densN ? (mMax / mNorth) : mMax;
            const int32_t stepW = densW ? (mMax / mWest ) : mMax;
            const int32_t stepE = densE ? (mMax / mEast ) : mMax;

            std::vector<uint32_t> poly;
            poly.reserve(static_cast<size_t>(mMax) * 4 + 4);

            // 绕格子一周 (先按 x+z+ 方向收集, 再整体反转成 CCW-from-above)。
            for (int32_t x = x0; x < x1; x += stepS) poly.push_back(indexAt(x, z0));
            for (int32_t z = z0; z < z1; z += stepE) poly.push_back(indexAt(x1, z));
            for (int32_t x = x1; x > x0; x -= stepN) poly.push_back(indexAt(x, z1));
            for (int32_t z = z1; z > z0; z -= stepW) poly.push_back(indexAt(x0, z));

            std::reverse(poly.begin(), poly.end());   // 统一成 CCW-from-above

            if (poly.size() < 3) continue;

            bool ok = true;
            for (uint32_t idx : poly) { if (idx == UINT32_MAX) { ok = false; break; } }
            if (!ok) continue;

            for (size_t i = 1; i + 1 < poly.size(); ++i) {
                out.triangles.push_back(poly[0]);
                out.triangles.push_back(poly[i]);
                out.triangles.push_back(poly[i + 1]);
            }

            // 线框: 这个多边形本身就是格子边界的闭环, 画它的周长 (不画内部扇形边)。
            for (size_t i = 0; i < poly.size(); ++i) {
                out.lines.push_back(poly[i]);
                out.lines.push_back(poly[(i + 1) % poly.size()]);
            }
        }
    }

    return true;
}

// ---------------------------------------------------------------------------
// 批量累积
// ---------------------------------------------------------------------------

void AppendToBatch(const Mesh& mesh, const ChunkBounds& bounds, int lod, BatchMesh& batch) {
    const uint32_t vertexOffset = static_cast<uint32_t>(batch.vertices.size());
    const uint32_t indexOffset  = static_cast<uint32_t>(batch.triangles.size());

    // 【性能陷阱】不要写 reserve(size() + 新增量) —— 那是"精确扩容",
    // 每追加一块都会重新分配并复制整个数组, 于是 n 块就是 O(n²) 的拷贝量。
    // 实测: 6828 块 / 46 万三角形, 网格生成因此花了 14.4 秒。
    //
    // 正确做法是几何扩容 (容量不足时翻倍), 这样 push_back 才是摊还 O(1)。
    const auto growFor = [](auto& vec, size_t extra) {
        const size_t needed = vec.size() + extra;
        if (vec.capacity() >= needed) return;
        vec.reserve(std::max(needed, vec.capacity() * 2));
    };
    growFor(batch.vertices,  mesh.vertices.size());
    growFor(batch.triangles, mesh.triangles.size());
    growFor(batch.lines,     mesh.lines.size());

    batch.vertices.insert(batch.vertices.end(), mesh.vertices.begin(), mesh.vertices.end());

    for (uint32_t idx : mesh.triangles) {
        batch.triangles.push_back(idx + vertexOffset);
    }
    for (uint32_t idx : mesh.lines) {
        batch.lines.push_back(idx + vertexOffset);
    }

    MeshBatchEntry entry;
    entry.bounds      = bounds;
    entry.lod         = lod;
    entry.firstIndex  = indexOffset;
    entry.indexCount  = static_cast<uint32_t>(mesh.triangles.size());
    // 这个字段是关键: 上传到 GPU 后, 每块的索引是相对整块的,
    // 绘制时必须用 vkCmdDrawIndexed(..., vertexOffset = entry.firstVertex, ...)
    entry.firstVertex = vertexOffset;
    entry.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
    batch.entries.push_back(entry);
}

// ---------------------------------------------------------------------------
// 邻居 LOD 查询
// ---------------------------------------------------------------------------

std::vector<NeighborLods> ComputeNeighborLods(const std::vector<ChunkLodInfo>& chunks) {
    std::vector<NeighborLods> result(chunks.size());
    if (chunks.empty()) return result;

    // 块边界都是"世界原点 + 2 的幂"的整数倍, 四舍五入成整数当 key 是安全的。
    const auto keyOf = [](float v) { return static_cast<int64_t>(std::llround(v)); };

    std::unordered_map<int64_t, std::vector<size_t>> byMinX, byMaxX, byMinZ, byMaxZ;
    const size_t reserveN = chunks.size() * 2 + 8;
    byMinX.reserve(reserveN); byMaxX.reserve(reserveN);
    byMinZ.reserve(reserveN); byMaxZ.reserve(reserveN);

    for (size_t i = 0; i < chunks.size(); ++i) {
        const auto& b = chunks[i].bounds;
        byMinX[keyOf(b.minX)].push_back(i);
        byMaxX[keyOf(b.maxX)].push_back(i);
        byMinZ[keyOf(b.minZ)].push_back(i);
        byMaxZ[keyOf(b.maxZ)].push_back(i);
    }

    // 在候选集合里找"垂直方向有正重叠"的最细 lod。
    // alongZ=true: 垂直方向是 Z 轴 (东/西邻居); false: X 轴 (南/北邻居)。
    const auto finestAdjacent = [&](const std::vector<size_t>& cand,
                                    size_t self,
                                    float lo, float hi,
                                    bool alongZ) -> int {
        int best = -1;
        for (size_t j : cand) {
            if (j == self) continue;
            const auto& ob = chunks[j].bounds;
            const float o0 = alongZ ? ob.minZ : ob.minX;
            const float o1 = alongZ ? ob.maxZ : ob.maxX;
            // 只碰到一个点不算邻居, 必须有正的公共长度
            if (o1 <= lo + 1e-3f || o0 >= hi - 1e-3f) continue;
            best = std::max(best, chunks[j].lod);
        }
        return best;
    };

    for (size_t i = 0; i < chunks.size(); ++i) {
        const auto& b = chunks[i].bounds;

        const auto eIt = byMinX.find(keyOf(b.maxX));
        if (eIt != byMinX.end()) {
            result[i].east = finestAdjacent(eIt->second, i, b.minZ, b.maxZ, true);
        }
        const auto wIt = byMaxX.find(keyOf(b.minX));
        if (wIt != byMaxX.end()) {
            result[i].west = finestAdjacent(wIt->second, i, b.minZ, b.maxZ, true);
        }
        const auto nIt = byMinZ.find(keyOf(b.maxZ));
        if (nIt != byMinZ.end()) {
            result[i].north = finestAdjacent(nIt->second, i, b.minX, b.maxX, false);
        }
        const auto sIt = byMaxZ.find(keyOf(b.minZ));
        if (sIt != byMaxZ.end()) {
            result[i].south = finestAdjacent(sIt->second, i, b.minX, b.maxX, false);
        }
    }

    return result;
}

}  // namespace vte::terrain
