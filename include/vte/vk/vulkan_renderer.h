// ============================================================================
//  Vulkan 实时地形窗口
// ----------------------------------------------------------------------------
//  这个头文件**刻意不包含 vulkan.h / GLFW/glfw3.h**, 只暴露一个函数。
//
//  原因: 让 vte_vk 库的 Vulkan / GLFW 依赖可以是 PRIVATE —— 任何 include 了
//  这个头的代码都不需要知道 Vulkan 的存在。上层 (比如以后的 node-addon-api
//  绑定, 或者换成 D3D/Metal 后端) 只要调 RunTerrainWindow 就行。
// ============================================================================
#pragma once

#include <string>

namespace vte::vk {

struct TerrainWindowConfig {
    int         width  = 1280;
    int         height = 720;
    std::string title  = "VulkanTerrainEngine";

    /// 地形随机种子。同一个种子永远得到同一张地形。
    unsigned int seed = 1337u;

    /// 着色器 (.spv) 所在目录。空字符串表示"可执行文件所在目录"。
    std::string shaderDir;

    /// 启动时进入线框模式 (窗口里按 G 可以随时切换)。
    /// 线框能一眼看出区块之间的接缝有没有对齐 —— 这是查 LOD 裂缝最快的办法。
    bool wireframe = false;

    /// 指定起始相机, 用于**可复现的截图/排查**。
    /// 不指定就用默认机位 (0,300,-1600) 朝 +Z 微微俯视。
    bool  hasCamera = false;
    float camX = 0.0f, camY = 300.0f, camZ = -1600.0f;
    float yawDeg = 0.0f;      ///< 0 = 朝 +Z, 90 = 朝 +X
    float pitchDeg = -11.5f;  ///< 负 = 向下看

    /// 【仅 Debug 构建生效】地形类型: "grassland" / "hills" / "mountains"
    /// (也接受 草原/丘陵/山地)。空 = Debug 默认 hills; "noise" = 旧的噪声地形。
    /// Debug 下窗口里按 T 也能循环切换。
    std::string terrainType;

    /// 【仅 Debug 构建生效】尺度压力测试: 地形高度 x10, 人物(视高) x0.1。
    bool scaleTest = true;

    /// 自动漫游: 不需要键鼠, 相机会自己前进并转向。
    /// 用途是客观验证"移动时掉不掉帧" —— 不用人坐在那里按 WASD。
    bool autoOrbit = false;

    /// 非空: 不显示窗口, 只渲染一帧, 把画面写成 PPM 到该路径后退出。
    /// 用于自动化验证 —— 不需要人肉看窗口就能检查渲染是否正确。
    std::string screenshotPath;
};

/// 打开窗口并进入实时渲染循环, 直到用户关闭窗口或按 Esc。
///
/// @return 0 正常退出; 非 0 表示初始化失败 (具体原因打印到控制台)。
int RunTerrainWindow(const TerrainWindowConfig& config);

}  // namespace vte::vk
