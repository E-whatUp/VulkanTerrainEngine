// ============================================================================
//  四边形网格生成 (quad-first) + LOD 接缝缝合
// ----------------------------------------------------------------------------
//  为什么坚持"四边形优先"
//  ---------------------------------------------------------------------------
//    四叉树 LOD 的每个叶子块天然是正方形。如果直接切成两个三角形, 会带来:
//      * 对角线方向产生各向异性的着色/法线伪影 (对角线两侧不连续)
//      * 无法直接用作 heightmap 位移、Catmull-Clark 细分、或导出四边面 OBJ
//      * UV/切线沿对角线走向, 贴图旋转 45°
//    所以底层按四边形组织, 只在最终提交 GPU 时才拆成三角形。
//    Mesh 结构同时保留 quads 和 triangles 两套索引, 由调用方决定用哪套。
//
//  LOD 接缝 (T-junction / 裂缝) 问题
//  ---------------------------------------------------------------------------
//    相邻两块 LOD 不同时, 细块边上有 2x 个顶点, 粗块边上只有 1x 个。
//    粗块那条边是一条**直边**, 而细块那条边中间有个顶点被地形抬高/压低,
//    于是两个面片之间出现一条可见的裂缝 —— 能直接看穿到天空。
//
//    工业界的三种做法:
//      (1) 加"裙边" (skirt): 沿块边缘垂直拉一圈面向下的三角形, 挡住缝隙。
//          —— 最简单, 但缝隙本身还在, 只是被遮住; 斜视角下会露馅。
//      (2) 顶点高差强制对齐 (geomipmapping): 把细边中间顶点的高度改成粗边
//          两端点的线性插值, 于是几何上严丝合缝。
//          —— 有效, 但会抹平边缘细节, 边缘处出现可见的"台阶"。
//      (3) 单边缝合 (本实现): 让**粗块那条边跳过中间顶点**, 直接跨过去。
//          于是相邻两块在被缝合的边上使用**完全相同的顶点序列**,
//          几何上完全无缝, 且不损失任何高度细节。
//
//    本实现采用 (3)。结果是: 靠近粗块的那条边会得到"退化的四边形"
//    (四边共线), 拆三角形时其中一个为零面积。这是几何上正确且无副作用的结果,
//    后续渲染阶段可以按面积过滤掉零面积三角形。这也意味着四边形数会略多于
//    N×N —— 这是无缝的必要代价, 由 ensureEdgeSeam 保证不出现悬挂节点。
//
//    lodGap 用来控制"最多允许邻居比自己粗/细几级":
//      lodGap = 0 -> 不缝合, 用来对比观察裂缝 (测试里会验证裂缝确实存在)
//      lodGap = 1 -> 标准 2:1 平衡四叉树
//      lodGap > 1 -> 需要多级缝合
//
//  顶点唯一性怎么保证
//  ---------------------------------------------------------------------------
//    每个顶点用整数格点坐标 (ix, iz) 作为唯一键, 用哈希表去重。
//    这样"细边重合进来的角点"与"细边自身生成的角点"会自动合并成同一个顶点,
//    不会出现重合顶点导致的法线问题。
// ============================================================================
#pragma once

#include <vte/terrain/height_field.h>
#include <vte/terrain/quadtree_lod.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace vte::terrain {

/// 网格顶点。
/// 注意: 位置和法线都用简单的 3 float, 刻意不引入 GLM —— 核心库要保持无图形依赖。
struct Vertex {
    float px = 0.0f, py = 0.0f, pz = 0.0f;   ///< 位置 (米)
    float nx = 0.0f, ny = 1.0f, nz = 0.0f;   ///< 法线 (归一化)
    float u  = 0.0f, v  = 0.0f;              ///< UV, 按块内 [0,1] 归一化
};

/// 一块地形的网格。
struct Mesh {
    std::vector<Vertex>        vertices;
    std::vector<uint32_t>      triangles;  ///< 3 的倍数
    std::vector<uint32_t>      quads;      ///< 4 的倍数 —— 四边形优先的原始拓扑

    /// 线框用的边索引, 2 的倍数 (LINE_LIST)。
    /// 每条边只出现一次, 而且**不含三角形对角线** —— 画出来就是干净的格子线,
    /// 不是"每个三角形三条边"的噪音。过渡带 (多边形扇) 边也算在内,
    /// 这一点很关键: LOD 缝合正好发生在过渡带上, 少了它线框就看不出接缝。
    std::vector<uint32_t>      lines;

    [[nodiscard]] size_t TriangleCount() const noexcept { return triangles.size() / 3; }
    [[nodiscard]] size_t QuadCount()     const noexcept { return quads.size() / 4; }
    [[nodiscard]] size_t LineCount()     const noexcept { return lines.size() / 2; }
    void Clear() { vertices.clear(); triangles.clear(); quads.clear(); lines.clear(); }
};

/// 邻接块的 LOD, 用于决定每条边怎么缝合。顺序: 0=南(-Z) 1=东(+X) 2=北(+Z) 3=西(-X)。
struct NeighborLods {
    int south = -1;   ///< -1 表示没有邻居 (边界), 按自身 LOD 处理
    int east  = -1;
    int north = -1;
    int west  = -1;
};

struct QuadMeshConfig {
    /// **最细级别** (lod = maxLod) 每边的四边形数。必须是 2 的幂。
    ///
    /// 为什么强制 2 的幂:
    ///   缝合时要把本块的边按邻居的 LOD 跳步采样。相邻 LOD 是 2:1 的关系,
    ///   只有分辨率取 2 的幂, 步长才恒为整数, 两块的边顶点才严格重合。
    ///   若不是 2 的幂 (例如 31 除以 4 得 7.75), 跳出的顶点会越走越偏,
    ///   生成重叠三角形或空洞。
    ///
    /// 默认 16 = 2^4, 对应 maxLod = 4。
    int quadsPerSide = 16;

    /// 最细 LOD 档位。必须与 QuadtreeConfig::maxLod 一致。
    ///
    /// 本块的实际分辨率按 LOD 递减:
    ///   本块 lod  L  ->  每边 2^(maxLod - L) x quadsPerSide 个四边形
    ///   邻居 lod  N  ->  本块这条边按邻居的网格密度采样 (即跳步)
    /// 相邻 LOD 正好 2:1, 于是粗块一条边跨过的距离 = 细块两个格子。
    int maxLod = 4;

    /// 每个顶点位置允许的最大数 (安全阀, 防止参数设错时把内存吃光)。
    size_t maxVertices = 1u << 20;

    /// 允许缝合的最大 LOD 差。0 = 关闭缝合 (会产生裂缝, 仅用于对比/测试)。
    int lodGap = 1;

    /// 超出高度场有效范围时, 是否把采样坐标钳制到边界内。
    /// 本项目目前的地形是有界的, 钳制可以避免边界块跑到范围外。
    bool clampToField = true;
};

/// 单块网格生成器。
class QuadMeshBuilder {
public:
    QuadMeshBuilder(const HeightField& field, const QuadMeshConfig& config);

    /// 生成一块地形的网格。
    ///
    /// @param bounds   块的世界范围
    /// @param lod      本块 LOD (0 = 最粗)
    /// @param neighbors 四邻的 LOD。用于单边缝合。
    /// @param out      输出网格 (会被 Clear 后填充)
    /// @return 成功返回 true; 顶点数超过 maxVertices 时返回 false 且 out 内容不确定。
    [[nodiscard]] bool Build(const ChunkBounds& bounds,
                             int lod,
                             const NeighborLods& neighbors,
                             Mesh& out) const;

    /// 供测试使用: 某条边应该分成几段 (按**邻居**的网格密度)。
    /// out 顺序同 NeighborLods (南/东/北/西)。
    void ComputeEdgeSegments(int lod, const NeighborLods& neighbors,
                             int outSegments[4]) const;

    /// 供测试使用: 本块在给定 lod 下的每边四边形数。
    [[nodiscard]] int QuadsPerSideForLod(int lod) const noexcept;

    /// 本块网格的每边格数。等价于 QuadsPerSideForLod, 但语义上明确表示
    /// "建网格"和"发射格子"用的是同一个值 (之前的 stride 间接映射就是在这里出的错)。
    [[nodiscard]] int GridSizeForLod(int lod) const noexcept;

    /// 供测试使用: 某条边的步长 (以"本块最细网格的格子"为单位)。
    /// step = 1 表示不跳点。
    [[nodiscard]] int EdgeStep(int lod, int neighborLod) const noexcept;

    /// 配置 (只读), 便于测试核对。
    [[nodiscard]] const QuadMeshConfig& Config() const noexcept { return config_; }

    /// quadsPerSide 是否为 2 的幂。缝合要求它为 2 的幂。
    [[nodiscard]] static bool IsPowerOfTwo(int v) noexcept;

private:
    const HeightField&  field_;
    QuadMeshConfig      config_;
};

// ---------------------------------------------------------------------------
// 批量累积: 把多个块的网格合并到共享缓冲, 并记录每块在缓冲中的区间。
// ---------------------------------------------------------------------------
/// 一个块在合并后的大缓冲中的位置。
/// 注意每块的**基准顶点** (baseVertex) 必须单独记录:
/// 索引是相对整块的, 上传 GPU 时需要用 vkCmdDrawIndexed 的 vertexOffset。
struct MeshBatchEntry {
    ChunkBounds bounds;
    int         lod = 0;
    uint32_t    firstIndex    = 0;  ///< 在 BatchMesh::triangles 中的起始位置
    uint32_t    indexCount    = 0;
    uint32_t    firstVertex   = 0;  ///< 在 BatchMesh::vertices 中的起始位置
    uint32_t    vertexCount   = 0;
};

struct BatchMesh {
    std::vector<Vertex>       vertices;
    std::vector<uint32_t>     triangles;
    std::vector<uint32_t>     lines;      ///< 线框边 (LINE_LIST, 2 的倍数)
    std::vector<MeshBatchEntry> entries;

    [[nodiscard]] size_t TriangleCount() const noexcept { return triangles.size() / 3; }
    [[nodiscard]] size_t LineCount()     const noexcept { return lines.size() / 2; }
};

/// 把若干已生成的块追加到同一个 batch。
/// 追加时会把该块的索引整体加上偏移, 使它们指向共享的顶点缓冲。
///
/// @param rebuildIndexBufferOnly 为 true 时只重排索引, 不动顶点
///        (因为顶点本来就是顺序追加的, 偏移量就是当时的顶点数)。
void AppendToBatch(const Mesh& mesh, const ChunkBounds& bounds, int lod, BatchMesh& batch);

/// 为一批块计算四邻的 LOD。
///
/// 缝合需要知道"邻居比我粗还是细", 才能决定要不要加密本块的边。
/// 四叉树叶节点是无缝铺满的, 所以"共享一条边"就是: 边界线重合, 且垂直方向
/// 有重叠。一个块的一条边可能同时贴着多个更细的块 (大小不同), 这时取
/// **最细的那个** lod —— 因为只要有一处更细, 本块这条边就必须加密到那个密度。
///
/// @param chunks 选择结果 (顺序与返回值一一对应)
/// @return 每块的四邻 lod; -1 表示该方向没有邻居 (世界边界)
[[nodiscard]] std::vector<NeighborLods> ComputeNeighborLods(
    const std::vector<ChunkLodInfo>& chunks);

}  // namespace vte::terrain
