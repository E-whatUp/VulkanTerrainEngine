// ============================================================================
//  软件光栅器 —— 用来"看见"地形, 并顺便验证网格与缝合
// ----------------------------------------------------------------------------
//  为什么不用光线步进:
//    光线步进 (raymarching) 直接对高度场求交, 完全不经过网格 ——
//    那样就验证不了四边形网格生成和 LOD 缝合是否正确。而裂缝、T 型接缝、
//    法线错乱这些问题只有真正把**网格画出来**才能看见。
//    所以这里老老实实写一个三角形光栅器, 走的是 Mesh 里那套真实数据,
//    与以后 Vulkan 渲染管线用的是同一份顶点/索引。
//
//  已实现: 透视投影、近平面裁剪、背面剔除、深度缓冲、透视正确插值、
//          基于法线和高度的地形着色。
//  未实现 (以后 Vulkan 阶段再做): 纹理、阴影、雾、抗锯齿、水面。
// ============================================================================
#pragma once

#include <vte/render/image.h>
#include <vte/terrain/height_field.h>
#include <vte/terrain/quad_mesh.h>
#include <vte/terrain/quadtree_lod.h>

#include <cstdint>
#include <string>

namespace vte::render {

/// 地形着色参数。
struct ShadingParams {
    /// 太阳方向 (会被归一化)。默认从左上前方照过来。
    float sunX = -0.45f;
    float sunY =  0.80f;
    float sunZ =  0.40f;

    /// 环境光强度 [0,1]。太低会让背光面全黑看不出地形。
    float ambient = 0.32f;

    /// 天空/背景色。
    image::Color sky{120, 155, 205};

    /// 要不要按坡度做"岩壁"着色。
    bool slopeShading = true;
};

/// 渲染统计。用来在测试里断言"到底画了多少东西"。
struct RenderStats {
    size_t chunksDrawn     = 0;
    size_t trianglesTotal  = 0;
    size_t trianglesCulled = 0;  ///< 背面剔除 + 视口外丢弃
    size_t trianglesClipped = 0; ///< 近平面上被裁掉的
    size_t verticesTotal   = 0;
    size_t pixelsShaded    = 0;
    size_t bboxEmpty       = 0;  ///< 诊断: 投影后落在视口外的三角形数
    size_t bboxFilled      = 0;  ///< 诊断: 包围盒与视口有交集的三角形数
    size_t areaPositive    = 0;  ///< 诊断: 屏幕有向面积为正的三角形数
    size_t areaNegative    = 0;  ///< 诊断: 屏幕有向面积为负的三角形数  ///< 实际通过深度测试并写入的像素数
};

/// 把一批块光栅化到 framebuffer。
///
/// @param field     高度场 (用于斜率/材质判定)
/// @param selection 四叉树选出的块集合
/// @param builder   四边形网格生成器
/// @param camera    摄像机
/// @param shading   着色参数
/// @param fb        输出图像 (会被覆盖)
/// @param outStats  可选统计输出
///
/// @return 没有错误则 true。目前只在"完全没有块"时也无条件返回 true。
bool RenderTerrainMesh(const terrain::HeightField& field,
                       const terrain::LodSelection& selection,
                       const terrain::QuadMeshBuilder& builder,
                       const terrain::CameraParams& camera,
                       const ShadingParams& shading,
                       image::Framebuffer& fb,
                       RenderStats* outStats = nullptr);

/// 计算某个世界点的材质颜色 (按高度和坡度)。
/// 公开出来方便单元测试; 也便于以后渲染阶段复用同一套配色。
image::Color TerrainColor(float height, float slope, const terrain::TerrainParams& params) noexcept;

}  // namespace vte::render
