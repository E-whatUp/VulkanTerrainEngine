// ============================================================================
//  相机控制器实现
// ============================================================================

#include "camera_controller.h"

#include <vte/terrain/height_field.h>

#include <GLFW/glfw3.h>

#ifdef _WIN32
// glfw3native.h 会带进 windows.h; 这里显式定义避免宏污染
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  define GLFW_EXPOSE_NATIVE_WIN32
#  include <GLFW/glfw3native.h>
#  include <imm.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace vte::vk {
namespace {

constexpr float kHalfPi = 1.5707963f;
constexpr float kMaxPitch = kHalfPi - 0.02f;

GLFWwindow* AsWindow(void* p) { return static_cast<GLFWwindow*>(p); }

}  // namespace

// ---------------------------------------------------------------------------
//  IME 屏蔽
// ---------------------------------------------------------------------------
//  为什么需要: Windows 下只要窗口是活动窗口, 系统输入法就会挂上 IME 上下文。
//  用中文输入法时按 WASD 会被 IME 吞掉 (它以为是拼音输入), 还会弹出候选框。
//
//  做法: 把窗口的输入法上下文显式设成 null (ImmAssociateContext(hwnd, nullptr))。
//  这是 DirectX / 游戏窗口最常用的做法, 等价于"这个窗口不参与文字输入"。
//
//  注意: 如果以后要做聊天框/改名输入, 需要在对输入框聚焦时把原来的 HIMC 恢复
//       (ImmAssociateContext(hwnd, oldHimc)), 失焦时再断开。
bool DisableImeForWindow(void* glfwWindow) {
#ifdef _WIN32
    if (!glfwWindow) return false;
    HWND hwnd = glfwGetWin32Window(AsWindow(glfwWindow));
    if (!hwnd) return false;

    // 返回旧的 HIMC; 现在不需要恢复, 所以直接丢弃。
    // 以后若要做输入框, 把这个返回值存起来, 聚焦时 ImmAssociateContext(hwnd, old)。
    ImmAssociateContext(hwnd, nullptr);
    return true;
#else
    (void)glfwWindow;
    return false;
#endif
}

// ---------------------------------------------------------------------------
//  初始化
// ---------------------------------------------------------------------------

void CameraController::Init(void* glfwWindow, const CameraConfig& cfg,
                            const terrain::HeightField* field) {
    window_ = glfwWindow;
    cfg_    = cfg;
    field_  = field;

    pos_   = cfg_.startPos;
    yaw_   = cfg_.startYaw;
    pitch_ = cfg_.startPitch;
    velY_  = 0.0f;

    // 一上来就断 IME, 不用等到点击捕获 —— 否则开局按 WASD 就被吃了。
    DisableImeForWindow(window_);

    if (window_) {
        glfwSetInputMode(AsWindow(window_), GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    }
}

void CameraController::Shutdown() {
    if (captured_) SetCaptured(false);
    window_ = nullptr;
}

// ---------------------------------------------------------------------------
//  方向
// ---------------------------------------------------------------------------

glm::vec3 CameraController::Forward() const {
    return glm::vec3(std::sin(yaw_) * std::cos(pitch_),
                     std::sin(pitch_),
                     std::cos(yaw_) * std::cos(pitch_));
}

glm::vec3 CameraController::FlatForward() const {
    glm::vec3 f(std::sin(yaw_), 0.0f, std::cos(yaw_));
    const float len = glm::length(f);
    return (len > 1e-5f) ? (f / len) : glm::vec3(0.0f, 0.0f, 1.0f);
}

glm::vec3 CameraController::RightVector() const {
    // right = forward × up。朝 +Z 时得到 -X —— 这就是相机的"右手边"。
    return glm::normalize(glm::cross(FlatForward(), glm::vec3(0.0f, 1.0f, 0.0f)));
}

// ---------------------------------------------------------------------------
//  鼠标
// ---------------------------------------------------------------------------

void CameraController::SetCaptured(bool captured) {
    captured_ = captured;
    pendingDx_ = pendingDy_ = 0.0;

    GLFWwindow* w = AsWindow(window_);
    if (!w) return;

    if (captured) {
        glfwSetInputMode(w, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
        // 原始鼠标运动: 绕过系统指针加速, 手感更线性。
        if (glfwRawMouseMotionSupported()) {
            glfwSetInputMode(w, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
        }
        DisableImeForWindow(window_);   // 再断一次, 防止切窗口后 IME 又挂上
    } else {
        glfwSetInputMode(w, GLFW_RAW_MOUSE_MOTION, GLFW_FALSE);
        glfwSetInputMode(w, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    }
}

void CameraController::OnCursorDelta(double dx, double dy) {
    if (!captured_ || autoOrbit_) return;

    // CURSOR_DISABLED 模式下光标位置会被 GLFW 重置, 偶尔会产生巨大的跳变。
    // 超过 400 像素的增量基本可以判定是重置, 丢掉这一帧。
    if (std::abs(dx) > 400.0 || std::abs(dy) > 400.0) return;

    pendingDx_ += dx;
    pendingDy_ += dy;
}

// ---------------------------------------------------------------------------
//  每帧更新
// ---------------------------------------------------------------------------

void CameraController::Update(float dt) {
    GLFWwindow* w = AsWindow(window_);
    if (!w || dt <= 0.0f) return;

    // ---- 自动漫游 (测试用) ----
    if (autoOrbit_) {
        yaw_ += dt * 0.25f;
        pos_ += Forward() * (cfg_.flySpeed * dt);
        return;
    }

    // ---- 鼠标转向 ----
    if (captured_ && (pendingDx_ != 0.0 || pendingDy_ != 0.0)) {
        // 【关键修复】老代码和上一版这里都是 "+= dx", 结果水平方向是反的:
        //   鼠标右移 -> yaw 增大 -> forward 转向 +X, 而相机朝 +Z 时 +X 在左边。
        yaw_   -= static_cast<float>(pendingDx_) * cfg_.mouseSensitivity;
        pitch_ -= static_cast<float>(pendingDy_) * cfg_.mouseSensitivity;
        pitch_ = std::clamp(pitch_, -kMaxPitch, kMaxPitch);

        pendingDx_ = 0.0;
        pendingDy_ = 0.0;
    }

    // ---- 模式切换 (F) ----
    const bool flyDown = glfwGetKey(w, GLFW_KEY_F) == GLFW_PRESS;
    if (flyDown && !prevFlyDown_) {
        flying_ = !flying_;
        velY_   = 0.0f;
        toggleFlying_ = true;
    }
    prevFlyDown_ = flyDown;

    // ---- 移动 ----
    float speed = flying_ ? cfg_.flySpeed : cfg_.walkSpeed;
    if (glfwGetKey(w, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
        glfwGetKey(w, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS) {
        speed *= cfg_.sprintMul;
    }

    glm::vec3 move(0.0f);
    if (glfwGetKey(w, GLFW_KEY_W) == GLFW_PRESS) move += FlatForward();
    if (glfwGetKey(w, GLFW_KEY_S) == GLFW_PRESS) move -= FlatForward();
    if (glfwGetKey(w, GLFW_KEY_D) == GLFW_PRESS) move += RightVector();
    if (glfwGetKey(w, GLFW_KEY_A) == GLFW_PRESS) move -= RightVector();

    if (glm::length(move) > 1e-5f) {
        move = glm::normalize(move) * (speed * dt);
        pos_ += move;
    }

    // ---- 垂直方向 ----
    const float groundY = field_ ? field_->Height(pos_.x, pos_.z) : 0.0f;
    groundY_ = groundY;

    if (flying_) {
        // 飞行: E 上升 / Q 下降, 不受重力; 但不许穿到地面以下
        if (glfwGetKey(w, GLFW_KEY_E) == GLFW_PRESS) pos_.y += speed * dt;
        if (glfwGetKey(w, GLFW_KEY_Q) == GLFW_PRESS) pos_.y -= speed * dt;
        const float floorY = groundY + cfg_.eyeHeight;
        if (pos_.y < floorY) { pos_.y = floorY; }
        grounded_ = (pos_.y <= floorY + 0.01f);
        velY_ = 0.0f;
    } else {
        // 走路: 重力 + 跳跃 (空格), 落到地形表面
        velY_ -= cfg_.gravity * dt;

        const bool jumpDown = glfwGetKey(w, GLFW_KEY_SPACE) == GLFW_PRESS;
        if (jumpDown && !prevJumpDown_ && grounded_) {
            velY_ = cfg_.jumpSpeed;
            grounded_ = false;
        }
        prevJumpDown_ = jumpDown;

        pos_.y += velY_ * dt;

        const float floorY = groundY + cfg_.eyeHeight;
        if (pos_.y <= floorY) {
            pos_.y = floorY;
            velY_ = 0.0f;
            grounded_ = true;
        } else {
            grounded_ = false;
        }
    }
}

}  // namespace vte::vk
