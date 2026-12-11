#include <vte/render/software_renderer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace vte::render {
namespace {

// ---------------------------------------------------------------------------
// 视图空间 (右手系, 相机看向 **-Z**, 与 Vulkan 约定一致)
// ---------------------------------------------------------------------------
struct ViewBasis {
    float rx, ry, rz;   // 右
    float ux, uy, uz;   // 上
    float fx, fy, fz;   // 前 (注意: 前 = -Z 方向, 也就是相机看向的方向)
    float px, py, pz;   // 位置
};

ViewBasis MakeViewBasis(const terrain::CameraParams& c) {
    const float cy = std::cos(c.yaw);
    const float sy = std::sin(c.yaw);
    const float cp = std::cos(c.pitch);
    const float sp = std::sin(c.pitch);

    ViewBasis b{};
    b.fx = sy * cp;
    b.fy = sp;
    b.fz = cy * cp;

    // right = normalize(forward × up), up = (0,1,0)
    float rx = -b.fz;
    float rz =  b.fx;
    const float rlen = std::sqrt(rx * rx + rz * rz);
    if (rlen > 1e-6f) { b.rx = rx / rlen; b.ry = 0.0f; b.rz = rz / rlen; }
    else              { b.rx = 1.0f;       b.ry = 0.0f; b.rz = 0.0f; }

    // up = right × forward
    b.ux = b.ry * b.fz - b.rz * b.fy;
    b.uy = b.rz * b.fx - b.rx * b.fz;
    b.uz = b.rx * b.fy - b.ry * b.fx;

    b.px = c.posX; b.py = c.posY; b.pz = c.posZ;
    return b;
}

/// 世界点 -> 视图空间。
/// 视图空间: X 右, Y 上, Z 向后 (所以前方的点是负 Z)。
struct ViewPoint {
    float x, y, z;
    float w = 1.0f;   // 视图空间的"前向深度" = -z, 用于透视插值
};

ViewPoint ToView(const ViewBasis& b, float wx, float wy, float wz) {
    const float dx = wx - b.px;
    const float dy = wy - b.py;
    const float dz = wz - b.pz;

    ViewPoint v{};
    v.x = dx * b.rx + dy * b.ry + dz * b.rz;
    v.y = dx * b.ux + dy * b.uy + dz * b.uz;
    // 前向 = dot(d, forward)。前方为正。
    const float forward = dx * b.fx + dy * b.fy + dz * b.fz;
    v.z = -forward;    // 视图空间 Z 向后, 所以前面是 -Z
    v.w = forward;     // 正的前向深度
    return v;
}

/// 视图空间 -> NDC。返回 false 表示该点在近平面之后, 不可投影。
bool ToNdc(const ViewPoint& v, float tanHalfV, float aspect, float nearZ, float& outX, float& outY) {
    if (v.w <= nearZ) return false;
    // x_ndc = (x / (w * tanHalfH)), y_ndc = (y / (w * tanHalfV))
    const float tanHalfH = tanHalfV * aspect;
    outX = v.x / (v.w * tanHalfH);
    outY = v.y / (v.w * tanHalfV);
    return true;
}

/// NDC (-1..1) -> 屏幕像素。Y 轴翻转 (图像 y 向下)。
struct ScreenVert {
    float sx = 0.0f;
    float sy = 0.0f;
    float invW = 0.0f;        // 1/w, 用于透视正确插值
    float wx = 0.0f, wy = 0.0f, wz = 0.0f;  // 世界位置
};

ScreenVert NdcToScreen(float ndcX, float ndcY, float invW,
                       float wx, float wy, float wz,
                       int w, int h) {
    ScreenVert s{};
    s.sx = (ndcX * 0.5f + 0.5f) * static_cast<float>(w);
    s.sy = (0.5f - ndcY * 0.5f) * static_cast<float>(h);
    s.invW = invW;
    s.wx = wx; s.wy = wy; s.wz = wz;
    return s;
}

/// 三角形有向面积 (屏幕空间)。
inline float EdgeFn(float ax, float ay, float bx, float by, float cx, float cy) {
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

}  // namespace

// ---------------------------------------------------------------------------
// 地形配色
// ---------------------------------------------------------------------------

image::Color TerrainColor(float height, float slope, const terrain::TerrainParams& params) noexcept {
    // slope = 1 - normal.y, 0 = 完全水平, 越大越陡。
    const float h = height;
    const float sea = params.seaLevel;
    const float amp = std::max(1.0f, params.amplitude);

    image::Color c;

    // 按高度分层: 滩涂 -> 草地 -> 岩石 -> 雪线
    if (h < sea + amp * 0.02f) {
        c = image::Color{196, 186, 150};                       // 滩涂/沙
    } else if (h < amp * 0.30f) {
        c = image::Color{ 74, 112,  62};                        // 低地森林
    } else if (h < amp * 0.55f) {
        c = image::Color{104, 128,  70};                        // 草地
    } else if (h < amp * 0.78f) {
        c = image::Color{122, 112,  96};                        // 裸岩
    } else {
        c = image::Color{238, 240, 245};                        // 雪
    }

    // 坡度着色: 陡的地方露出岩土色。
    // 阈值 0.32 对应约 70° 的坡 —— 再陡就基本站不住植被了。
    if (slope > 0.32f) {
        const float t = std::min(1.0f, (slope - 0.32f) / 0.30f);
        const image::Color rock{112, 100,  88};
        c.r = static_cast<uint8_t>(c.r + (rock.r - c.r) * t);
        c.g = static_cast<uint8_t>(c.g + (rock.g - c.g) * t);
        c.b = static_cast<uint8_t>(c.b + (rock.b - c.b) * t);
    }

    return c;
}

// ---------------------------------------------------------------------------
// 主渲染
// ---------------------------------------------------------------------------

bool RenderTerrainMesh(const terrain::HeightField& field,
                       const terrain::LodSelection& selection,
                       const terrain::QuadMeshBuilder& builder,
                       const terrain::CameraParams& camera,
                       const ShadingParams& shading,
                       image::Framebuffer& fb,
                       RenderStats* outStats) {
    RenderStats stats{};

    const int W = fb.Width();
    const int H = fb.Height();
    if (W <= 0 || H <= 0) return false;

    // 深度缓冲必须清成"远平面之外", 不能清成 1.0。
    //
    // 这里的深度值是**沿视线的真实距离 (米)**, 范围从 nearPlane 到 farPlane
    // (几十到几千)。清成 1.0 的话, 任何 depth >= 1.0 的像素都会被深度测试
    // 判为"更远"而丢弃 —— 结果一个像素都画不出来, 整张图只剩天空色。
    // 这是本项目渲染全黑/全天空的真正原因。
    fb.Clear(shading.sky, camera.farPlane + 1.0f);

    const ViewBasis view = MakeViewBasis(camera);
    const float tanHalfV = std::tan(camera.verticalFovRadians * 0.5f);
    const float aspect   = static_cast<float>(W) / static_cast<float>(H);

    // 太阳方向归一化
    float sx = shading.sunX, sy = shading.sunY, sz = shading.sunZ;
    {
        const float len = std::sqrt(sx * sx + sy * sy + sz * sz);
        if (len > 1e-6f) { sx /= len; sy /= len; sz /= len; }
        else             { sx = 0.0f; sy = 1.0f; sz = 0.0f; }
    }

    const auto& params = field.Params();
    terrain::Mesh mesh;

    // 一次性算出每块的四邻 LOD —— 缝合靠它判断"本块这条边要不要加密"。
    // 早期版本这里传的是全 -1 的空邻居表, 于是缝合代码从未生效, 相邻块
    // 密度不同时就留下了 T 型接缝 (画面上的细白缝)。
    const auto neighborLods = terrain::ComputeNeighborLods(selection.chunks);

    // 小块缓冲区, 复用以避免每块重新分配。
    for (size_t ci = 0; ci < selection.chunks.size(); ++ci) {
        const auto& chunk = selection.chunks[ci];
        if (!builder.Build(chunk.bounds, chunk.lod, neighborLods[ci], mesh)) {
            continue;
        }

        stats.chunksDrawn++;
        stats.verticesTotal += mesh.vertices.size();
        stats.trianglesTotal += mesh.TriangleCount();

        // ---------------- 逐三角形光栅化 ----------------
        for (size_t t = 0; t + 2 < mesh.triangles.size(); t += 3) {
            const terrain::Vertex& a = mesh.vertices[mesh.triangles[t + 0]];
            const terrain::Vertex& b = mesh.vertices[mesh.triangles[t + 1]];
            const terrain::Vertex& c = mesh.vertices[mesh.triangles[t + 2]];

            ViewPoint va = ToView(view, a.px, a.py, a.pz);
            ViewPoint vb = ToView(view, b.px, b.py, b.pz);
            ViewPoint vc = ToView(view, c.px, c.py, c.pz);

            // ---- 近平面裁剪 ----
            // 只要有顶点在近平面之后, 整个三角形先丢弃。
            // 严格做法是把它切成 1~2 个新三角形, 但这里地形块很大且相机
            // 通常在地形上方, 近平面后方的情况很少, 直接丢弃的视觉代价可接受。
            const float nearZ = camera.nearPlane;
            const bool aIn = va.w > nearZ;
            const bool bIn = vb.w > nearZ;
            const bool cIn = vc.w > nearZ;
            if (!aIn || !bIn || !cIn) {
                stats.trianglesClipped++;
                continue;
            }

            float ax, ay, bx, by, cx, cy;
            if (!ToNdc(va, tanHalfV, aspect, nearZ, ax, ay) ||
                !ToNdc(vb, tanHalfV, aspect, nearZ, bx, by) ||
                !ToNdc(vc, tanHalfV, aspect, nearZ, cx, cy)) {
                stats.trianglesClipped++;
                continue;
            }

            const ScreenVert sa = NdcToScreen(ax, ay, 1.0f / va.w, a.px, a.py, a.pz, W, H);
            const ScreenVert sb = NdcToScreen(bx, by, 1.0f / vb.w, b.px, b.py, b.pz, W, H);
            const ScreenVert sc = NdcToScreen(cx, cy, 1.0f / vc.w, c.px, c.py, c.pz, W, H);

            // ---- 背面剔除 ----
            // 我们的顶点绕序 (四边形 i00->i10->i11->i01) 投影到"y 轴向下"的
            // 屏幕坐标后, **正面三角形的有向面积为正**。
            // 网格的绕序约定是"从 +Y 俯视逆时针"(CCW), 投影到 y 轴向下的屏幕坐标后,
            // 正面三角形的有向面积为**负**, 所以要剔除 area >= 0。
            //
            // 注意: 这个符号和 quad_mesh 的绕序是一对, 改动任何一个都要同步改另一个,
            // 否则整张图会只剩天空色 (曾经就是因为符号写反查了很久)。
            const float area = EdgeFn(sa.sx, sa.sy, sb.sx, sb.sy, sc.sx, sc.sy);
            if (area > 0.0f) ++stats.areaPositive; else ++stats.areaNegative;
            if (area >= 0.0f) {
                stats.trianglesCulled++;
                continue;
            }

            // ---- 包围盒 ----
            int minX = static_cast<int>(std::floor(std::min({sa.sx, sb.sx, sc.sx})));
            int maxX = static_cast<int>(std::ceil (std::max({sa.sx, sb.sx, sc.sx})));
            int minY = static_cast<int>(std::floor(std::min({sa.sy, sb.sy, sc.sy})));
            int maxY = static_cast<int>(std::ceil (std::max({sa.sy, sb.sy, sc.sy})));

            minX = std::max(minX, 0);
            minY = std::max(minY, 0);
            maxX = std::min(maxX, W - 1);
            maxY = std::min(maxY, H - 1);
            if (minX > maxX || minY > maxY) {
                stats.bboxEmpty++;
                stats.trianglesCulled++;
                continue;
            }

            stats.bboxFilled++;


            // ---- 重心坐标插值 ----
            // 用 1/w 加权做透视正确插值。
            const float invArea = 1.0f / area;

            for (int py = minY; py <= maxY; ++py) {
                for (int px = minX; px <= maxX; ++px) {
                    const float fx = static_cast<float>(px) + 0.5f;
                    const float fy = static_cast<float>(py) + 0.5f;

                    // 重心坐标 (与面积同向)
                    const float w0 = EdgeFn(sb.sx, sb.sy, sc.sx, sc.sy, fx, fy) * invArea;
                    const float w1 = EdgeFn(sc.sx, sc.sy, sa.sx, sa.sy, fx, fy) * invArea;
                    const float w2 = EdgeFn(sa.sx, sa.sy, sb.sx, sb.sy, fx, fy) * invArea;

                    if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;

                    // 透视正确: 先按 invW 加权插值, 再除以加权后的 invW
                    const float iw = w0 * sa.invW + w1 * sb.invW + w2 * sc.invW;
                    if (iw <= 1e-9f) continue;
                    const float invIw = 1.0f / iw;

                    // 世界位置的高度。目前只有高度参与着色 (按高度分层配色),
                    // XZ 会在接入纹理/细节贴图后用到, 那时再补插值。
                    const float wy = (w0 * sa.wy * sa.invW + w1 * sb.wy * sb.invW + w2 * sc.wy * sc.invW) * invIw;

                    // 深度 = 前向距离 w (越小越近)
                    const float depth = 1.0f / iw;
                    if (depth < camera.nearPlane || depth > camera.farPlane) continue;
                    if (depth >= fb.GetDepth(px, py)) continue;

                    // ---- 着色 ----
                    // 法线在顶点上, 这里做简单平均 (等价于把顶点法线当常量插值)。
                    const float nx = a.nx * w0 + b.nx * w1 + c.nx * w2;
                    const float ny = a.ny * w0 + b.ny * w1 + c.ny * w2;
                    const float nz = a.nz * w0 + b.nz * w1 + c.nz * w2;
                    const float nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
                    const float invN = (nlen > 1e-6f) ? (1.0f / nlen) : 0.0f;
                    const float unx = nx * invN;
                    const float uny = ny * invN;
                    const float unz = nz * invN;

                    float diffuse = unx * sx + uny * sy + unz * sz;
                    if (diffuse < 0.0f) diffuse = 0.0f;

                    const float slope = shading.slopeShading ? (1.0f - uny) : 0.0f;
                    image::Color base = TerrainColor(wy, slope, params);

                    const float lit = shading.ambient + (1.0f - shading.ambient) * diffuse;

                    image::Color outc;
                    outc.r = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(base.r) * lit));
                    outc.g = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(base.g) * lit));
                    outc.b = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(base.b) * lit));

                    fb.SetPixel(px, py, outc);
                    fb.SetDepth(px, py, depth);
                    stats.pixelsShaded++;
                }
            }
        }
    }

    if (outStats != nullptr) *outStats = stats;
    return true;
}

}  // namespace vte::render
