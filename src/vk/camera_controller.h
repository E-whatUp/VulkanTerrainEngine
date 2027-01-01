// ============================================================================
//  相机控制器 (vte_vk 内部使用, 不对外暴露)
// ----------------------------------------------------------------------------
//  从老项目「寻光0.0.1」搬过来的东西:
//    * 前向向量 = (sin(yaw)cos(pitch), sin(pitch), cos(yaw)cos(pitch))
//      (FileName.cpp:1005-1011, 公式本身是对的)
//    * 右向量、WASD 合成、重力 + 跳跃 + 地面钳制
//      (FileName.cpp:1013-1066)
//    * 鼠标捕获: 隐藏光标、限制在窗口内、每帧取增量
//      (FileName.cpp:619-655) —— 但改用 GLFW 的 CURSOR_DISABLED + 原始鼠标,
//      比 SetCursorPos 回中更稳 (不会被屏幕边缘吃掉一段)
//
//  另外修掉了老代码/我上一版都有的问题:
//    * **水平转向反了**: 鼠标右移 -> yaw 增大 -> forward 转向 +X, 而相机
//      朝 +Z 时 +X 在**左边**。所以必须 yaw -= dx, 而不是 +=。
//    * **输入法捣乱**: 见 DisableImeForWindow()。Win32 下手动断开 IME 上下文,
//      否则中文输入法会吃掉按键、弹出候选框。
// ============================================================================
#pragma once

#include <glm/glm.hpp>

namespace vte::terrain { class HeightField; }

namespace vte::vk {

struct CameraConfig {
    glm::vec3 startPos {0.0f, 300.0f, -1600.0f};
    float     startYaw   = 0.0f;       // 0 = 朝 +Z
    float     startPitch = -0.20f;     // 负 = 向下看

    float eyeHeight      = 1.8f;       // 走路时眼睛离地高度 (米)
    float walkSpeed      = 18.0f;      // 走路速度 (米/秒)
    float flySpeed       = 220.0f;     // 飞行速度 (米/秒)
    float sprintMul      = 4.0f;       // Shift 倍率
    float gravity        = 22.0f;      // 重力加速度 (米/秒²)
    float jumpSpeed      = 9.0f;       // 起跳初速度 (米/秒)
    float mouseSensitivity = 0.0022f;  // 弧度 / 像素
};

class CameraController {
public:
    void Init(void* glfwWindow, const CameraConfig& cfg, const terrain::HeightField* field);
    void Shutdown();

    /// 每帧调用: 处理键盘、重力、跳跃、地面碰撞。
    void Update(float dt);

    /// 鼠标增量 (由窗口回调转发)。未捕获时忽略。
    void OnCursorDelta(double dx, double dy);

    /// 捕获/释放鼠标。捕获时会隐藏光标并断开 IME。
    void SetCaptured(bool captured);
    [[nodiscard]] bool Captured() const { return captured_; }

    /// 调试用: 改眼睛离地高度 / 瞬移 (不重置视角)。
    void SetEyeHeight(float h) { cfg_.eyeHeight = h; }
    void Teleport(const glm::vec3& pos) { pos_ = pos; velY_ = 0.0f; }

    /// 自动漫游 (测试用): 自己前进并转向, 不依赖输入。
    void SetAutoOrbit(bool on) { autoOrbit_ = on; }
    [[nodiscard]] bool AutoOrbit() const { return autoOrbit_; }

    // --- 供渲染与 LOD 使用 ---
    [[nodiscard]] glm::vec3 Eye() const { return pos_; }
    [[nodiscard]] glm::vec3 Forward() const;
    [[nodiscard]] float Yaw() const { return yaw_; }
    [[nodiscard]] float Pitch() const { return pitch_; }
    [[nodiscard]] float GroundHeight() const { return groundY_; }
    [[nodiscard]] bool  Flying() const { return flying_; }
    [[nodiscard]] bool  OnGround() const { return grounded_; }

    /// 鼠标捕获状态变了就置位, 让窗口决定是否释放/退出。
    [[nodiscard]] bool ConsumeToggleFlying() { const bool v = toggleFlying_; toggleFlying_ = false; return v; }

private:
    [[nodiscard]] glm::vec3 FlatForward() const;
    [[nodiscard]] glm::vec3 RightVector() const;

    void*   window_ = nullptr;      // GLFWwindow*, 这里只当不透明句柄
    const terrain::HeightField* field_ = nullptr;
    CameraConfig cfg_{};

    glm::vec3 pos_ {0.0f, 300.0f, -1600.0f};
    float     yaw_   = 0.0f;
    float     pitch_ = -0.20f;

    float velY_    = 0.0f;
    float groundY_ = 0.0f;
    bool  grounded_ = false;
    bool  flying_   = true;         // 默认飞行; 按 F 切走路
    bool  captured_ = false;
    bool  autoOrbit_ = false;
    bool  toggleFlying_ = false;
    bool  prevJumpDown_ = false;
    bool  prevFlyDown_  = false;

    // 鼠标增量累积 (回调里推进来, Update 里消费)
    double pendingDx_ = 0.0;
    double pendingDy_ = 0.0;
};

/// 断开窗口的 IME 上下文。返回 false 表示当前平台不支持 (非 Windows)。
bool DisableImeForWindow(void* glfwWindow);

}  // namespace vte::vk
