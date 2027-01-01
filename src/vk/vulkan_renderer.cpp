// ============================================================================
//  Vulkan 实时地形渲染器
// ----------------------------------------------------------------------------
//  整体流程 (Vulkan 的固定套路, 按顺序看就不难):
//
//    1. 实例 (VkInstance)        —— 告诉驱动"我要用 Vulkan"
//    2. 表面 (VkSurfaceKHR)      —— 窗口和 Vulkan 的桥梁
//    3. 物理设备 (显卡)           —— 挑一块支持 图形+呈现 的
//    4. 逻辑设备 + 队列            —— 真正拿来提交命令
//    5. 交换链 (VkSwapchainKHR)   —— 一叠可以轮流显示的画面
//    6. 渲染通道 (VkRenderPass)   —— 描述"画到哪、怎么开始/结束"
//    7. 图形管线 (VkPipeline)     —— 着色器 + 各种固定功能状态
//    8. 帧缓冲 (VkFramebuffer)    —— 把交换链图像和渲染通道绑在一起
//    9. 顶点/索引缓冲             —— 地形网格
//   10. 命令缓冲 + 同步对象        —— 每帧录命令、等 GPU
//   11. 循环: 等窗口事件 -> 更新相机 -> 重新生成网格(必要时) -> 画 -> 呈现
//
//  与软件光栅器共用同一套地形数据 (quad_mesh / quadtree_lod), 所以两边画面
//  应该长得很像 —— 这一点可以用来交叉验证。
// ============================================================================

#include <vte/vk/vulkan_renderer.h>

#include "camera_controller.h"

#include <vte/terrain/height_field.h>
#include <vte/terrain/quadtree_lod.h>
#include <vte/terrain/quad_mesh.h>
#include <vte/terrain/terrain_presets.h>
#include <vte/util/console_utf8.h>

#include <vulkan/vulkan.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

namespace vte::vk {
namespace {

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------

void Fail(const std::string& what) {
    std::cerr << "[Vulkan] 失败: " << what << "\n";
}

/// 检查 VkResult 并在失败时打印可读的错误。
bool Check(VkResult r, const std::string& what) {
    if (r == VK_SUCCESS) return true;
    char buf[64];
    std::snprintf(buf, sizeof(buf), " (VkResult=%d)", static_cast<int>(r));
    Fail(what + buf);
    return false;
}

/// 把文件整个读进来。
bool ReadFile(const std::string& path, std::vector<char>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize size = f.tellg();
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(size));
    return static_cast<bool>(f.read(out.data(), size));
}

struct QueueFamilyIndices {
    uint32_t graphics = UINT32_MAX;
    uint32_t present  = UINT32_MAX;
    bool Complete() const { return graphics != UINT32_MAX && present != UINT32_MAX; }
};

struct SwapchainSupport {
    VkSurfaceCapabilitiesKHR        caps{};
    std::vector<VkSurfaceFormatKHR> formats;
    std::vector<VkPresentModeKHR>   presentModes;
};

// 调试回调: 让验证层的问题直接打到控制台
VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void*) {
    const char* tag = "info";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)        tag = "ERROR";
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) tag = "WARN";
    std::cerr << "[验证层/" << tag << "] " << (data && data->pMessage ? data->pMessage : "") << "\n";
    return VK_FALSE;
}

// ---------------------------------------------------------------------------
// 主类
// ---------------------------------------------------------------------------
class TerrainWindow {
public:
    explicit TerrainWindow(const TerrainWindowConfig& cfg) : cfg_(cfg) {}
    ~TerrainWindow() {
        Shutdown();
    }

    int Run();

private:
    // --- 初始化各步 ---
    bool InitWindow();
    bool InitVulkan();
    bool CreateInstance();
    bool CreateSurface();
    bool PickPhysicalDevice();
    bool CreateLogicalDevice();
    bool CreateSwapchain();
    bool CreateImageViews();
    bool CreateRenderPass();
    bool CreateDescriptorlessPipeline();
    bool CreateDepthResources();
    bool CreateFramebuffers();
    bool CreateCommandPool();
    bool CreateSyncObjects();
    bool CreateTerrainBuffers();

    // --- 每帧 ---
    bool DrawFrame();
    void OnCursorPos(double x, double y);
    void OnMouseButton(int button, int action);
    void RebuildTerrainIfNeeded(bool force);
    terrain::BatchMesh BuildTerrainBatch(const terrain::CameraParams& cam, size_t* outChunks);
    void WorkerLoop();
    bool UploadMesh(const terrain::BatchMesh& batch);

#ifndef NDEBUG
    // --- Debug 专用: 预设地形类型 + 尺度实验 (Release 不启用) ---
    /// 按 debugType_ (1 草原 / 2 丘陵 / 3 山地) 生成高度图并接进高度场,
    /// 然后强制重建网格。scaleTest 打开时高度 x10、视高 x0.1。
    void DebugApplyPresetTerrain();
#endif
    bool RecordCommandBuffer(VkCommandBuffer cmd, uint32_t imageIndex);
    bool RecreateSwapchain();
    void Shutdown();

    // --- 小工具 ---
    uint32_t FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) const;
    bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                      VkMemoryPropertyFlags props, VkBuffer& buf, VkDeviceMemory& mem) const;
    void DestroyBuffer(VkBuffer& buf, VkDeviceMemory& mem, VkDeviceSize& capacity) const;
    VkShaderModule CreateShaderModule(const std::vector<char>& code) const;
    bool CreateImage(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage,
                     VkImage& image, VkDeviceMemory& mem) const;
    bool WriteScreenshot(VkDeviceMemory mem, uint32_t w, uint32_t h, const std::string& path) const;
    VkExtent2D ChooseExtent(const VkSurfaceCapabilitiesKHR& caps) const;
    VkSurfaceFormatKHR ChooseFormat(const std::vector<VkSurfaceFormatKHR>& formats) const;
    VkPresentModeKHR ChoosePresentMode(const std::vector<VkPresentModeKHR>& modes) const;
    SwapchainSupport QuerySwapchainSupport(VkPhysicalDevice dev) const;
    QueueFamilyIndices FindQueueFamilies(VkPhysicalDevice dev) const;

    TerrainWindowConfig cfg_;

    GLFWwindow* window_ = nullptr;

    // Vulkan 核心对象
    VkInstance       instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR     surface_  = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice         device_   = VK_NULL_HANDLE;
    VkQueue          graphicsQueue_ = VK_NULL_HANDLE;
    VkQueue          presentQueue_  = VK_NULL_HANDLE;
    QueueFamilyIndices queues_;

    // 交换链
    VkSwapchainKHR            swapchain_ = VK_NULL_HANDLE;
    std::vector<VkImage>      swapImages_;
    std::vector<VkImageView>  swapViews_;
    VkFormat                  swapFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D                swapExtent_{0, 0};

    // 渲染通道与管线
    VkRenderPass     renderPass_     = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline       pipeline_       = VK_NULL_HANDLE;
    // 线框管线: 拓扑换成 LINE_LIST (画 quad_mesh 生成的边索引)。
    //
    // 【为什么不用 polygonMode = VK_POLYGON_MODE_LINE】
    //   AMD 的 Windows 驱动不支持 fillModeNonSolid 特性 (实测 RX Vega 10 为 false),
    //   管线创建会直接失败。而 LINE_LIST 是 core 拓扑, 任何设备都支持。
    //   而且它只画四边形边、不画对角线, 比"三角形线框"干净得多。
    VkPipeline       pipelineWire_   = VK_NULL_HANDLE;
    bool             wireframe_      = false;
    // 线框用的边索引缓冲 (与三角形索引分开, 拓扑不同不能共用)
    VkBuffer       lineBuffer_   = VK_NULL_HANDLE;
    VkDeviceMemory lineMemory_   = VK_NULL_HANDLE;
    VkDeviceSize   lineCapacity_ = 0;
    uint32_t       lineCount_    = 0;

    // 深度
    VkFormat       depthFormat_ = VK_FORMAT_D32_SFLOAT;
    VkImage        depthImage_  = VK_NULL_HANDLE;
    VkDeviceMemory depthMemory_ = VK_NULL_HANDLE;
    VkImageView    depthView_   = VK_NULL_HANDLE;

    std::vector<VkFramebuffer> framebuffers_;

    // 命令与同步
    VkCommandPool                commandPool_ = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> commandBuffers_;
    static constexpr uint32_t    kFramesInFlight = 2;
    std::array<VkSemaphore, kFramesInFlight> imageAvailable_{};
    std::vector<VkSemaphore>     renderFinished_;
    std::array<VkFence, kFramesInFlight> inFlight_{};
    uint32_t currentFrame_ = 0;

    // 地形
    terrain::HeightField    field_;
    terrain::QuadtreeConfig quadtreeCfg_;
    terrain::QuadMeshConfig meshCfg_;
    std::unique_ptr<terrain::QuadtreeLod>    quadtree_;
    std::unique_ptr<terrain::QuadMeshBuilder> meshBuilder_;

    VkBuffer       vertexBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory vertexMemory_ = VK_NULL_HANDLE;
    VkDeviceSize   vertexCapacity_ = 0;
    uint32_t       vertexCount_ = 0;

    VkBuffer       indexBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory indexMemory_ = VK_NULL_HANDLE;
    VkDeviceSize   indexCapacity_ = 0;
    uint32_t       indexCount_ = 0;

    // 相机 (转向 / 移动 / 跳跃 / 鼠标捕获 / IME 屏蔽 都封装在这里)
    CameraController camera_;
    double lastCursorX_ = 0.0;
    double lastCursorY_ = 0.0;
    bool   hasLastCursor_ = false;
    bool escWasDown_ = false;
    bool hudToggleWasDown_ = false;
    bool wireToggleWasDown_ = false;
    bool hudVisible_ = true;

    // Debug 专用: 预设地形 / 尺度实验 (Release 下这些成员闲置)
    std::string terrainLabel_ = "default";     // HUD 上显示的地形类型
    float       projNear_ = 1.0f;              // 尺度实验时缩小, 否则贴地会裁掉地面

    // 片元着色器的配色参数: 按当前地形的实际高度范围归一 (而不是写死 220m)
    float colorMinY_ = 0.0f;
    float colorMaxY_ = 220.0f;
    float colorSnowStart_ = 0.78f;             // 归一化雪线; >= 1.5 表示不下雪
#ifndef NDEBUG
    std::unique_ptr<terrain::Heightmap> debugMap_;
    bool debugScale_ = false;
    int  debugType_ = 2;                       // 1 草原 2 丘陵 3 山地
    bool debugEnabled_ = false;                // false = 旧噪声地形
    bool typeToggleWasDown_ = false;
#endif

    // 计时 / 节流
    std::chrono::steady_clock::time_point lastFrameTime_;
    std::chrono::steady_clock::time_point lastRebuildTime_;
    glm::vec3 lastRebuildPos_{99999.0f};
    float     lastRebuildYaw_ = 999.0f;

    bool framebufferResized_ = false;
    std::chrono::steady_clock::time_point fpsWindowStart_ = std::chrono::steady_clock::now();
    uint32_t fpsFrames_ = 0;
    float waitMsAccum_ = 0.0f;    // 每帧等 GPU 的累计耗时 (ms)
    float submitMsAccum_ = 0.0f;
    float presentMsAccum_ = 0.0f;

    // 后台网格生成
    std::thread             worker_;
    std::mutex              jobMutex_;
    std::condition_variable jobCv_;
    bool                    jobPending_ = false;
    bool                    jobQuit_    = false;
    std::atomic<bool>       workerBusy_{false};   // 后台正在建块 (Debug 切地形时要等它)
    terrain::CameraParams   jobCam_{};
    std::mutex              resultMutex_;
    terrain::BatchMesh      resultBatch_;
    size_t                  resultChunks_ = 0;
    float                   resultMs_     = 0.0f;
    bool                    resultReady_  = false;

    // 截图模式 (自动化验证用)
    bool           wantShot_     = false;
    VkBuffer       shotBuffer_   = VK_NULL_HANDLE;
    VkDeviceMemory shotMemory_   = VK_NULL_HANDLE;
    VkDeviceSize   shotCapacity_ = 0;
    uint64_t frameCounter_ = 0;
};

// ---------------------------------------------------------------------------
// 初始化
// ---------------------------------------------------------------------------

bool TerrainWindow::InitWindow() {
    if (glfwInit() != GLFW_TRUE) {
        Fail("glfwInit");
        return false;
    }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);

    // 截图模式不显示窗口: 离屏渲染一帧即可。
    if (!cfg_.screenshotPath.empty()) {
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    }

    window_ = glfwCreateWindow(cfg_.width, cfg_.height,
                               cfg_.title.c_str(), nullptr, nullptr);
    if (!window_) {
        Fail("glfwCreateWindow");
        return false;
    }

    // 尺寸变化时只置标志, 在渲染循环里安全地重建交换链。
    glfwSetWindowUserPointer(window_, this);
    // 鼠标: 增量转向 (回调里累加, 主循环消费)
    glfwSetCursorPosCallback(window_, [](GLFWwindow* w, double x, double y) {
        auto* self = static_cast<TerrainWindow*>(glfwGetWindowUserPointer(w));
        if (self) self->OnCursorPos(x, y);
    });
    glfwSetMouseButtonCallback(window_, [](GLFWwindow* w, int button, int action, int) {
        auto* self = static_cast<TerrainWindow*>(glfwGetWindowUserPointer(w));
        if (self) self->OnMouseButton(button, action);
    });
    glfwSetFramebufferSizeCallback(window_, [](GLFWwindow* w, int, int) {
        auto* self = static_cast<TerrainWindow*>(glfwGetWindowUserPointer(w));
        if (self) self->framebufferResized_ = true;
    });
    return true;
}

QueueFamilyIndices TerrainWindow::FindQueueFamilies(VkPhysicalDevice dev) const {
    QueueFamilyIndices idx;
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(dev, &count, nullptr);
    std::vector<VkQueueFamilyProperties> fams(count);
    vkGetPhysicalDeviceQueueFamilyProperties(dev, &count, fams.data());

    for (uint32_t i = 0; i < count; ++i) {
        if ((fams[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && idx.graphics == UINT32_MAX) {
            idx.graphics = i;
        }
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface_, &present);
        if (present && idx.present == UINT32_MAX) idx.present = i;
    }
    return idx;
}

SwapchainSupport TerrainWindow::QuerySwapchainSupport(VkPhysicalDevice dev) const {
    SwapchainSupport s;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(dev, surface_, &s.caps);

    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(dev, surface_, &n, nullptr);
    if (n) { s.formats.resize(n); vkGetPhysicalDeviceSurfaceFormatsKHR(dev, surface_, &n, s.formats.data()); }

    vkGetPhysicalDeviceSurfacePresentModesKHR(dev, surface_, &n, nullptr);
    if (n) { s.presentModes.resize(n); vkGetPhysicalDeviceSurfacePresentModesKHR(dev, surface_, &n, s.presentModes.data()); }
    return s;
}

bool TerrainWindow::CreateInstance() {
    VkApplicationInfo app{};
    app.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName   = "VulkanTerrainEngine";
    app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app.pEngineName        = "VulkanTerrainEngine";
    app.engineVersion      = VK_MAKE_VERSION(0, 1, 0);
    // 设备只支持 1.2 (见 env-selfcheck 报告), 所以请求 1.2 而不是头文件版本。
    app.apiVersion         = VK_API_VERSION_1_2;

    uint32_t extCount = 0;
    const char** exts = glfwGetRequiredInstanceExtensions(&extCount);
    std::vector<const char*> extensions(exts, exts + extCount);

    // 验证层 (可选)
    const char* kValidation = "VK_LAYER_KHRONOS_validation";
    bool hasValidation = false;
    {
        uint32_t n = 0;
        vkEnumerateInstanceLayerProperties(&n, nullptr);
        std::vector<VkLayerProperties> layers(n);
        vkEnumerateInstanceLayerProperties(&n, layers.data());
        for (const auto& l : layers) {
            if (std::strcmp(l.layerName, kValidation) == 0) { hasValidation = true; break; }
        }
    }
    std::vector<const char*> layers;
    if (hasValidation) layers.push_back(kValidation);

    // 调试消息需要 VK_EXT_debug_utils
    bool hasDebugUtils = false;
    {
        uint32_t n = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> props(n);
        vkEnumerateInstanceExtensionProperties(nullptr, &n, props.data());
        for (const auto& p : props) {
            if (std::strcmp(p.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0) {
                hasDebugUtils = true; break;
            }
        }
    }
    if (hasValidation && hasDebugUtils) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    VkInstanceCreateInfo ci{};
    ci.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo        = &app;
    ci.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();
    ci.enabledLayerCount       = static_cast<uint32_t>(layers.size());
    ci.ppEnabledLayerNames     = layers.data();

    if (!Check(vkCreateInstance(&ci, nullptr, &instance_), "vkCreateInstance")) return false;
    std::cout << "  VkInstance 创建成功 (验证层: "
              << (hasValidation ? "已启用" : "不可用") << ")\n";

    if (hasValidation && hasDebugUtils) {
        VkDebugUtilsMessengerCreateInfoEXT dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dci.pfnUserCallback = DebugCallback;

        auto createFn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
        if (createFn) createFn(instance_, &dci, nullptr, &debugMessenger_);
    }
    return true;
}

bool TerrainWindow::CreateSurface() {
    return Check(glfwCreateWindowSurface(instance_, window_, nullptr, &surface_),
                 "glfwCreateWindowSurface");
}

bool TerrainWindow::PickPhysicalDevice() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    if (count == 0) { Fail("没有找到支持 Vulkan 的物理设备"); return false; }

    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());

    VkPhysicalDevice fallback = VK_NULL_HANDLE;
    for (VkPhysicalDevice d : devices) {
        const auto idx = FindQueueFamilies(d);
        const auto sup = QuerySwapchainSupport(d);
        if (!sup.formats.empty() && !sup.presentModes.empty()) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(d, &props);
            std::cout << "  选用设备: " << props.deviceName
                      << " (API " << VK_VERSION_MAJOR(props.apiVersion) << "."
                      << VK_VERSION_MINOR(props.apiVersion) << "."
                      << VK_VERSION_PATCH(props.apiVersion) << ")\n";
            if (idx.Complete()) return physical_ = d, queues_ = idx, true;
            if (fallback == VK_NULL_HANDLE) fallback = d;
        }
        (void)idx;
    }
    if (fallback != VK_NULL_HANDLE) { physical_ = fallback; queues_ = FindQueueFamilies(fallback); return true; }
    Fail("没有同时支持 图形 和 呈现 队列的设备");
    return false;
}

bool TerrainWindow::CreateLogicalDevice() {
    const float priority = 1.0f;

    // 图形族和呈现族可能是同一个 (很多集成显卡就是), 去重后每个族建一个队列。
    uint32_t families[2] = {queues_.graphics, queues_.present};
    uint32_t uniqueCount = 0;
    for (int i = 0; i < 2; ++i) {
        bool dup = false;
        for (uint32_t j = 0; j < uniqueCount; ++j) {
            if (families[j] == families[i]) { dup = true; break; }
        }
        if (!dup) families[uniqueCount++] = families[i];
    }

    std::vector<VkDeviceQueueCreateInfo> qcis;
    for (uint32_t i = 0; i < uniqueCount; ++i) {
        VkDeviceQueueCreateInfo qi{};
        qi.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qi.queueFamilyIndex = families[i];
        qi.queueCount       = 1;
        qi.pQueuePriorities = &priority;
        qcis.push_back(qi);
    }

    const char* devExts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceFeatures features{};

    VkDeviceCreateInfo ci{};
    ci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    ci.queueCreateInfoCount    = static_cast<uint32_t>(qcis.size());
    ci.pQueueCreateInfos       = qcis.data();
    ci.enabledExtensionCount   = 1;
    ci.ppEnabledExtensionNames = devExts;
    ci.pEnabledFeatures        = &features;

    if (!Check(vkCreateDevice(physical_, &ci, nullptr, &device_), "vkCreateDevice")) return false;

    vkGetDeviceQueue(device_, queues_.graphics, 0, &graphicsQueue_);
    vkGetDeviceQueue(device_, queues_.present,  0, &presentQueue_);
    std::cout << "  VkDevice 创建成功 (图形队列族 " << queues_.graphics
              << ", 呈现队列族 " << queues_.present << ")\n";
    return true;
}
VkExtent2D TerrainWindow::ChooseExtent(const VkSurfaceCapabilitiesKHR& caps) const {
    if (caps.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
        return caps.currentExtent;
    }
    int w = 0, h = 0;
    glfwGetFramebufferSize(window_, &w, &h);
    VkExtent2D e{static_cast<uint32_t>(std::max(w, 1)), static_cast<uint32_t>(std::max(h, 1))};
    e.width  = std::clamp(e.width,  caps.minImageExtent.width,  caps.maxImageExtent.width);
    e.height = std::clamp(e.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    return e;
}

VkSurfaceFormatKHR TerrainWindow::ChooseFormat(const std::vector<VkSurfaceFormatKHR>& formats) const {
    // 优先用**非线性** (UNORM) 格式: 我们的着色器直接输出最终颜色,
    // 用 sRGB 格式会被驱动额外做一次线性->sRGB 编码, 画面会比软件光栅器亮一截。
    const VkFormat prefer[] = {
        VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
        VK_FORMAT_B8G8R8A8_SRGB,  VK_FORMAT_R8G8B8A8_SRGB,
    };
    for (VkFormat p : prefer) {
        for (const auto& f : formats) {
            if (f.format == p && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return f;
        }
    }
    return formats[0];
}

VkPresentModeKHR TerrainWindow::ChoosePresentMode(const std::vector<VkPresentModeKHR>& modes) const {
    // MAILBOX = 三缓冲, 不锁帧; 没有就退回 FIFO (垂直同步, 一定支持)。
    for (auto m : modes) if (m == VK_PRESENT_MODE_MAILBOX_KHR) return m;
    return VK_PRESENT_MODE_FIFO_KHR;
}

bool TerrainWindow::CreateSwapchain() {
    const auto sup = QuerySwapchainSupport(physical_);
    const auto fmt = ChooseFormat(sup.formats);
    const auto mode = ChoosePresentMode(sup.presentModes);
    const auto extent = ChooseExtent(sup.caps);

    uint32_t imageCount = sup.caps.minImageCount + 1;
    if (sup.caps.maxImageCount > 0) imageCount = std::min(imageCount, sup.caps.maxImageCount);

    VkSwapchainCreateInfoKHR ci{};
    ci.sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface          = surface_;
    ci.minImageCount    = imageCount;
    ci.imageFormat      = fmt.format;
    ci.imageColorSpace  = fmt.colorSpace;
    ci.imageExtent      = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ci.preTransform     = sup.caps.currentTransform;
    ci.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode      = mode;
    ci.clipped          = VK_TRUE;
    ci.oldSwapchain     = VK_NULL_HANDLE;

    const uint32_t indices[2] = {queues_.graphics, queues_.present};
    if (queues_.graphics != queues_.present) {
        ci.imageSharingMode      = VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount = 2;
        ci.pQueueFamilyIndices   = indices;
    } else {
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }

    if (!Check(vkCreateSwapchainKHR(device_, &ci, nullptr, &swapchain_), "vkCreateSwapchainKHR")) return false;

    uint32_t n = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    swapImages_.resize(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, swapImages_.data());

    swapFormat_ = fmt.format;
    swapExtent_ = extent;
    std::cout << "  交换链: " << swapExtent_.width << "x" << swapExtent_.height
              << ", " << n << " 张图像, 格式 " << static_cast<int>(swapFormat_)
              << (mode == VK_PRESENT_MODE_MAILBOX_KHR ? ", MAILBOX" : ", FIFO") << "\n";
    return true;
}

bool TerrainWindow::CreateImageViews() {
    swapViews_.resize(swapImages_.size());
    for (size_t i = 0; i < swapImages_.size(); ++i) {
        VkImageViewCreateInfo ci{};
        ci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ci.image                           = swapImages_[i];
        ci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
        ci.format                          = swapFormat_;
        ci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        ci.subresourceRange.levelCount     = 1;
        ci.subresourceRange.layerCount     = 1;
        if (!Check(vkCreateImageView(device_, &ci, nullptr, &swapViews_[i]), "vkCreateImageView")) return false;
    }
    return true;
}

bool TerrainWindow::CreateRenderPass() {
    VkAttachmentDescription atts[2]{};

    // 颜色附件
    atts[0].format         = swapFormat_;
    atts[0].samples        = VK_SAMPLE_COUNT_1_BIT;
    atts[0].loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    atts[0].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    atts[0].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    atts[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[0].initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    atts[0].finalLayout    = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    // 深度附件
    atts[1].format         = depthFormat_;
    atts[1].samples        = VK_SAMPLE_COUNT_1_BIT;
    atts[1].loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    atts[1].storeOp        = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    atts[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    atts[1].finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    VkSubpassDescription sub{};
    sub.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount    = 1;
    sub.pColorAttachments       = &colorRef;
    sub.pDepthStencilAttachment = &depthRef;

    // 子通道依赖: 等图像可用, 且颜色写入完成后才能呈现
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass      = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass      = 0;
    deps[0].srcStageMask    = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    deps[0].dstStageMask    = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    deps[0].srcAccessMask   = 0;
    deps[0].dstAccessMask   = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass      = 0;
    deps[1].dstSubpass      = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask    = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask    = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    deps[1].srcAccessMask   = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask   = 0;

    VkRenderPassCreateInfo ci{};
    ci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ci.attachmentCount = 2;
    ci.pAttachments    = atts;
    ci.subpassCount    = 1;
    ci.pSubpasses      = &sub;
    ci.dependencyCount = 2;
    ci.pDependencies   = deps;
    return Check(vkCreateRenderPass(device_, &ci, nullptr, &renderPass_), "vkCreateRenderPass");
}

VkShaderModule TerrainWindow::CreateShaderModule(const std::vector<char>& code) const {
    VkShaderModuleCreateInfo ci{};
    ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = code.size();
    ci.pCode    = reinterpret_cast<const uint32_t*>(code.data());
    VkShaderModule m = VK_NULL_HANDLE;
    if (!Check(vkCreateShaderModule(device_, &ci, nullptr, &m), "vkCreateShaderModule")) return VK_NULL_HANDLE;
    return m;
}

bool TerrainWindow::CreateDescriptorlessPipeline() {
    const std::string dir = cfg_.shaderDir;
    std::vector<char> vsCode, fsCode;
    if (!ReadFile(dir + "/terrain.vert.spv", vsCode)) {
        Fail("读不到着色器: " + dir + "/terrain.vert.spv");
        return false;
    }
    if (!ReadFile(dir + "/terrain.frag.spv", fsCode)) {
        Fail("读不到着色器: " + dir + "/terrain.frag.spv");
        return false;
    }

    VkShaderModule vs = CreateShaderModule(vsCode);
    VkShaderModule fs = CreateShaderModule(fsCode);
    if (!vs || !fs) return false;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName  = "main";

    // 顶点布局必须与 terrain::Vertex 完全一致:
    //   float px,py,pz, nx,ny,nz, u,v   ->  stride 32 字节
    VkVertexInputBindingDescription binding{};
    binding.binding   = 0;
    binding.stride    = sizeof(terrain::Vertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription attrs[3]{};
    attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(terrain::Vertex, px)};
    attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(terrain::Vertex, nx)};
    attrs[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT,    offsetof(terrain::Vertex, u)};

    VkPipelineVertexInputStateCreateInfo vin{};
    vin.sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vin.vertexBindingDescriptionCount   = 1;
    vin.pVertexBindingDescriptions      = &binding;
    vin.vertexAttributeDescriptionCount = 3;
    vin.pVertexAttributeDescriptions    = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount  = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    // 网格绕序是"从 +Y 俯视逆时针", 所以逆时针是正面。
    rs.cullMode    = VK_CULL_MODE_BACK_BIT;
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable  = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    cba.blendEnable    = VK_FALSE;

    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments    = &cba;

    const VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates    = dynStates;

    // push constant: 一个 mat4 (64 字节), 只在顶点阶段用
    VkPushConstantRange pcRange{};
    // 顶点阶段用 mat4, 片元阶段用后面的 vec4 配色参数
    pcRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pcRange.offset     = 0;
    pcRange.size       = sizeof(glm::mat4) + sizeof(glm::vec4);

    VkPipelineLayoutCreateInfo plci{};
    plci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges    = &pcRange;
    if (!Check(vkCreatePipelineLayout(device_, &plci, nullptr, &pipelineLayout_), "vkCreatePipelineLayout")) {
        vkDestroyShaderModule(device_, vs, nullptr);
        vkDestroyShaderModule(device_, fs, nullptr);
        return false;
    }

    VkGraphicsPipelineCreateInfo pci{};
    pci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount          = 2;
    pci.pStages             = stages;
    pci.pVertexInputState   = &vin;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState      = &vp;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState   = &ms;
    pci.pDepthStencilState  = &ds;
    pci.pColorBlendState    = &cb;
    pci.pDynamicState       = &dyn;
    pci.layout              = pipelineLayout_;
    pci.renderPass          = renderPass_;
    pci.subpass             = 0;

    bool ok = Check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pci, nullptr, &pipeline_),
                    "vkCreateGraphicsPipelines");

    // 第二条: 线框。拓扑是 LINE_LIST, 输入的是"边索引"而不是三角形索引。
    // 剔除必须关掉 —— 线没有正反面。
    if (ok) {
        ia.topology    = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        rs.cullMode    = VK_CULL_MODE_NONE;
        ok = Check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pci, nullptr, &pipelineWire_),
                   "vkCreateGraphicsPipelines(line)");
    }
    vkDestroyShaderModule(device_, vs, nullptr);
    vkDestroyShaderModule(device_, fs, nullptr);
    return ok;
}

uint32_t TerrainWindow::FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) const {
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(physical_, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) return i;
    }
    return UINT32_MAX;
}

bool TerrainWindow::CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                 VkMemoryPropertyFlags props,
                                 VkBuffer& buf, VkDeviceMemory& mem) const {
    VkBufferCreateInfo ci{};
    ci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    ci.size        = size;
    ci.usage       = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!Check(vkCreateBuffer(device_, &ci, nullptr, &buf), "vkCreateBuffer")) return false;

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, buf, &req);

    VkMemoryAllocateInfo ai{};
    ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, props);
    if (ai.memoryTypeIndex == UINT32_MAX) { Fail("找不到合适的显存类型"); return false; }
    if (!Check(vkAllocateMemory(device_, &ai, nullptr, &mem), "vkAllocateMemory")) return false;
    return Check(vkBindBufferMemory(device_, buf, mem, 0), "vkBindBufferMemory");
}

void TerrainWindow::DestroyBuffer(VkBuffer& buf, VkDeviceMemory& mem, VkDeviceSize& capacity) const {
    if (buf != VK_NULL_HANDLE) { vkDestroyBuffer(device_, buf, nullptr); buf = VK_NULL_HANDLE; }
    if (mem != VK_NULL_HANDLE) { vkFreeMemory(device_, mem, nullptr); mem = VK_NULL_HANDLE; }
    capacity = 0;
}

bool TerrainWindow::CreateImage(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage,
                                VkImage& image, VkDeviceMemory& mem) const {
    VkImageCreateInfo ci{};
    ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType     = VK_IMAGE_TYPE_2D;
    ci.extent        = {w, h, 1};
    ci.mipLevels     = 1;
    ci.arrayLayers   = 1;
    ci.format        = format;
    ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ci.usage         = usage;
    ci.samples       = VK_SAMPLE_COUNT_1_BIT;
    ci.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    if (!Check(vkCreateImage(device_, &ci, nullptr, &image), "vkCreateImage")) return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, image, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX) { Fail("深度图找不到显存类型"); return false; }
    if (!Check(vkAllocateMemory(device_, &ai, nullptr, &mem), "vkAllocateMemory(image)")) return false;
    return Check(vkBindImageMemory(device_, image, mem, 0), "vkBindImageMemory");
}

bool TerrainWindow::CreateDepthResources() {
    const VkFormat candidates[] = {
        VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT,
    };
    bool found = false;
    for (VkFormat f : candidates) {
        VkFormatProperties p{};
        vkGetPhysicalDeviceFormatProperties(physical_, f, &p);
        if (p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            depthFormat_ = f; found = true; break;
        }
    }
    if (!found) { Fail("找不到可用的深度格式"); return false; }

    if (!CreateImage(swapExtent_.width, swapExtent_.height, depthFormat_,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, depthImage_, depthMemory_)) {
        return false;
    }

    VkImageViewCreateInfo ci{};
    ci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ci.image                           = depthImage_;
    ci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    ci.format                          = depthFormat_;
    ci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_DEPTH_BIT;
    ci.subresourceRange.levelCount     = 1;
    ci.subresourceRange.layerCount     = 1;
    return Check(vkCreateImageView(device_, &ci, nullptr, &depthView_), "vkCreateImageView(depth)");
}

bool TerrainWindow::CreateFramebuffers() {
    framebuffers_.resize(swapViews_.size());
    for (size_t i = 0; i < swapViews_.size(); ++i) {
        const VkImageView atts[2] = {swapViews_[i], depthView_};
        VkFramebufferCreateInfo ci{};
        ci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        ci.renderPass      = renderPass_;
        ci.attachmentCount = 2;
        ci.pAttachments    = atts;
        ci.width           = swapExtent_.width;
        ci.height          = swapExtent_.height;
        ci.layers          = 1;
        if (!Check(vkCreateFramebuffer(device_, &ci, nullptr, &framebuffers_[i]), "vkCreateFramebuffer")) return false;
    }
    return true;
}

bool TerrainWindow::CreateCommandPool() {
    VkCommandPoolCreateInfo ci{};
    ci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    ci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ci.queueFamilyIndex = queues_.graphics;
    return Check(vkCreateCommandPool(device_, &ci, nullptr, &commandPool_), "vkCreateCommandPool");
}

bool TerrainWindow::CreateSyncObjects() {
    VkSemaphoreCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;   // 第一帧不会卡在等待上

    // renderFinished 按交换链图像数分配 (不是按帧数), 避免"同一信号量被
    // 上一帧的呈现占用"这类验证层报错。
    renderFinished_.resize(swapImages_.size(), VK_NULL_HANDLE);
    for (size_t i = 0; i < renderFinished_.size(); ++i) {
        if (!Check(vkCreateSemaphore(device_, &si, nullptr, &renderFinished_[i]), "vkCreateSemaphore")) return false;
    }
    for (uint32_t i = 0; i < kFramesInFlight; ++i) {
        if (!Check(vkCreateSemaphore(device_, &si, nullptr, &imageAvailable_[i]), "vkCreateSemaphore")) return false;
        if (!Check(vkCreateFence(device_, &fi, nullptr, &inFlight_[i]), "vkCreateFence")) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// 地形
// ---------------------------------------------------------------------------

bool TerrainWindow::CreateTerrainBuffers() {
    // 先建一个"够用"的容量, 之后按需扩容 (容量不足才重建, 否则只 memcpy)。
    const VkDeviceSize initialVerts = 4u * 1024u * 1024u;   // 4 MB
    const VkDeviceSize initialIdx   = 4u * 1024u * 1024u;
    if (!CreateBuffer(initialVerts,
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      vertexBuffer_, vertexMemory_)) return false;
    vertexCapacity_ = initialVerts;

    if (!CreateBuffer(initialIdx,
                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      indexBuffer_, indexMemory_)) return false;
    indexCapacity_ = initialIdx;

    // 线框边索引: 单独一个 buffer, 因为拓扑不同 (LINE_LIST) 不能和三角形共用。
    // 大小约为三角形索引的 1/3 (每格 8 个边索引 vs 6 个三角索引)。
    const VkDeviceSize initialLine = 2u * 1024u * 1024u;
    if (!CreateBuffer(initialLine,
                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      lineBuffer_, lineMemory_)) return false;
    lineCapacity_ = initialLine;
    return true;
}

bool TerrainWindow::UploadMesh(const terrain::BatchMesh& batch) {
    const VkDeviceSize vBytes = batch.vertices.size() * sizeof(terrain::Vertex);
    const VkDeviceSize iBytes = batch.triangles.size() * sizeof(uint32_t);
    const VkDeviceSize lBytes = batch.lines.size() * sizeof(uint32_t);

    if (vBytes > vertexCapacity_) {
        vkDeviceWaitIdle(device_);
        DestroyBuffer(shotBuffer_, shotMemory_, shotCapacity_);
    DestroyBuffer(vertexBuffer_, vertexMemory_, vertexCapacity_);
        VkDeviceSize cap = std::max<VkDeviceSize>(vBytes * 3 / 2, 4u * 1024u * 1024u);
        if (!CreateBuffer(cap, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          vertexBuffer_, vertexMemory_)) return false;
        vertexCapacity_ = cap;
    }
    if (iBytes > indexCapacity_) {
        vkDeviceWaitIdle(device_);
        DestroyBuffer(indexBuffer_, indexMemory_, indexCapacity_);
        VkDeviceSize cap = std::max<VkDeviceSize>(iBytes * 3 / 2, 4u * 1024u * 1024u);
        if (!CreateBuffer(cap, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          indexBuffer_, indexMemory_)) return false;
        indexCapacity_ = cap;
    }
    if (lBytes > lineCapacity_) {
        vkDeviceWaitIdle(device_);
        DestroyBuffer(lineBuffer_, lineMemory_, lineCapacity_);
        VkDeviceSize cap = std::max<VkDeviceSize>(lBytes * 3 / 2, 2u * 1024u * 1024u);
        if (!CreateBuffer(cap, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          lineBuffer_, lineMemory_)) return false;
        lineCapacity_ = cap;
    }

    void* p = nullptr;
    if (vBytes > 0) {
        if (!Check(vkMapMemory(device_, vertexMemory_, 0, vBytes, 0, &p), "vkMapMemory(vertex)")) return false;
        std::memcpy(p, batch.vertices.data(), static_cast<size_t>(vBytes));
        vkUnmapMemory(device_, vertexMemory_);
    }
    if (iBytes > 0) {
        if (!Check(vkMapMemory(device_, indexMemory_, 0, iBytes, 0, &p), "vkMapMemory(index)")) return false;
        std::memcpy(p, batch.triangles.data(), static_cast<size_t>(iBytes));
        vkUnmapMemory(device_, indexMemory_);
    }
    if (lBytes > 0) {
        if (!Check(vkMapMemory(device_, lineMemory_, 0, lBytes, 0, &p), "vkMapMemory(line)")) return false;
        std::memcpy(p, batch.lines.data(), static_cast<size_t>(lBytes));
        vkUnmapMemory(device_, lineMemory_);
    }

    vertexCount_ = static_cast<uint32_t>(batch.vertices.size());
    indexCount_  = static_cast<uint32_t>(batch.triangles.size());
    lineCount_   = static_cast<uint32_t>(batch.lines.size());
    return true;
}

// ---------------------------------------------------------------------------
// 地形重建
// ---------------------------------------------------------------------------
// 【为什么要有后台线程】
//   一次完整重建 (四叉树选择 + 邻居查询 + 6828 块网格 + 上传) 实测约 600ms。
//   如果放在渲染线程上, 相机一动就会卡住半秒 —— 这就是"一动就卡"的原因。
//
//   现在改成: 渲染线程只负责"提交任务"和"取回结果", 真正生成网格在后台线程。
//   主线程始终按 60fps 出帧, 网格算好后只做一次 vkDeviceWaitIdle + 上传 (约 10ms)。
// ---------------------------------------------------------------------------

terrain::BatchMesh TerrainWindow::BuildTerrainBatch(const terrain::CameraParams& cam,
                                                    size_t* outChunks) {
    const auto selection = quadtree_->Select(cam);
    const auto neighbors = terrain::ComputeNeighborLods(selection.chunks);

    const size_t n = selection.chunks.size();

    // 【多线程建块】
    //   每块网格完全独立: Build 只读 field_ / config_, 邻居 LOD 已经提前算好,
    //   所以可以按块并行。实测这台 8 核机器: Release 重建 600ms -> ~100ms,
    //   Debug (慢 7~8 倍) 4s -> ~0.6s, 走路时不会明显落后。
    //   合并 (AppendToBatch) 仍在调用线程顺序做, 因为它要往同一个大缓冲追加。
    const unsigned hw = std::thread::hardware_concurrency();
    const unsigned threadCount = (n < 256) ? 1u
                                           : std::min<unsigned>(hw == 0 ? 1u : hw, 8u);

    std::vector<terrain::Mesh> meshes(n);
    std::vector<uint8_t>       built(n, 0);

    if (threadCount <= 1) {
        for (size_t i = 0; i < n; ++i) {
            const auto& c = selection.chunks[i];
            if (meshBuilder_->Build(c.bounds, c.lod, neighbors[i], meshes[i])) built[i] = 1;
        }
    } else {
        std::atomic<size_t> next{0};
        auto work = [&]() {
            for (;;) {
                const size_t i = next.fetch_add(1, std::memory_order_relaxed);
                if (i >= n) break;
                const auto& c = selection.chunks[i];
                if (meshBuilder_->Build(c.bounds, c.lod, neighbors[i], meshes[i])) built[i] = 1;
            }
        };
        std::vector<std::thread> pool;
        pool.reserve(threadCount - 1);
        for (unsigned t = 0; t + 1 < threadCount; ++t) pool.emplace_back(work);
        work();                                   // 主线程也干一份
        for (auto& th : pool) th.join();
    }

    terrain::BatchMesh batch;
    for (size_t i = 0; i < n; ++i) {
        if (!built[i]) continue;
        terrain::AppendToBatch(meshes[i], selection.chunks[i].bounds, selection.chunks[i].lod, batch);
    }
    if (outChunks) *outChunks = selection.chunks.size();
    return batch;
}

void TerrainWindow::WorkerLoop() {
    for (;;) {
        terrain::CameraParams cam{};
        {
            std::unique_lock<std::mutex> lk(jobMutex_);
            jobCv_.wait(lk, [this] { return jobPending_ || jobQuit_; });
            if (jobQuit_) return;
            cam = jobCam_;
            jobPending_ = false;
        }

        workerBusy_.store(true);
        size_t chunks = 0;
        const auto t0 = std::chrono::steady_clock::now();
        terrain::BatchMesh batch = BuildTerrainBatch(cam, &chunks);
        const float ms = std::chrono::duration<float, std::milli>(
            std::chrono::steady_clock::now() - t0).count();

        {
            std::lock_guard<std::mutex> lk(resultMutex_);
            resultBatch_   = std::move(batch);
            resultChunks_  = chunks;
            resultMs_      = ms;
            resultReady_   = true;
        }
        workerBusy_.store(false);
    }
}

void TerrainWindow::RebuildTerrainIfNeeded(bool force) {
    const auto now = std::chrono::steady_clock::now();

    // ---- 1) 有结果就取回来上传 (在渲染线程做, 因为要碰 Vulkan) ----
    if (resultReady_) {
        terrain::BatchMesh batch;
        size_t chunks = 0;
        float ms = 0.0f;
        {
            std::lock_guard<std::mutex> lk(resultMutex_);
            batch        = std::move(resultBatch_);
            chunks       = resultChunks_;
            ms           = resultMs_;
            resultReady_ = false;
        }
        // 上传前等 GPU 空闲: 顶点缓冲可能还在被上一帧使用。
        if (device_ != VK_NULL_HANDLE) vkDeviceWaitIdle(device_);
        if (UploadMesh(batch)) {
            std::printf("  地形就绪: %zu 块, %zu 顶点, %zu 三角形 (后台耗时 %.0f ms)\n",
                        chunks, batch.vertices.size(), batch.triangles.size() / 3,
                        static_cast<double>(ms));
            std::fflush(stdout);
        }
        return;
    }

    // ---- 2) 决定是否需要提交新任务 ----
    const glm::vec3 eye = camera_.Eye();
    const float moved  = glm::length(eye - lastRebuildPos_);
    const float turned = std::abs(camera_.Yaw() - lastRebuildYaw_);
    const bool need = force || moved > 150.0f || turned > 0.20f;
    if (!need) return;

    {
        std::lock_guard<std::mutex> lk(jobMutex_);
        if (jobPending_) return;          // 后台还在忙, 这一轮跳过 (只保留最新任务)
        lastRebuildPos_ = eye;
        lastRebuildYaw_ = camera_.Yaw();

        jobCam_.posX = eye.x;
        jobCam_.posY = eye.y;
        jobCam_.posZ = eye.z;
        jobCam_.yaw  = camera_.Yaw();
        jobCam_.pitch = camera_.Pitch();
        jobCam_.verticalFovRadians = glm::radians(60.0f);
        jobCam_.screenHeightPixels = cfg_.height;
        jobCam_.farPlane = 20000.0f;
        jobCam_.nearPlane = (projNear_ > 0.0f) ? projNear_ : 0.1f;
        jobPending_ = true;
    }
    jobCv_.notify_one();

    // force = 初始化/截图: 必须同步等结果, 否则窗口还没网格可画。
    if (force) {
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(resultMutex_);
                if (resultReady_) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        RebuildTerrainIfNeeded(/*force=*/false);   // 立刻取回并上传
    }
}

// 相机
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 绘制
// ---------------------------------------------------------------------------

bool TerrainWindow::RecordCommandBuffer(VkCommandBuffer cmd, uint32_t imageIndex) {
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (!Check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer")) return false;

    VkClearValue clears[2]{};
    clears[0].color        = {{0.47f, 0.61f, 0.80f, 1.0f}};   // 天空色, 与软件渲染器一致
    clears[1].depthStencil = {1.0f, 0};

    VkRenderPassBeginInfo rp{};
    rp.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass        = renderPass_;
    rp.framebuffer       = framebuffers_[imageIndex];
    rp.renderArea.offset = {0, 0};
    rp.renderArea.extent = swapExtent_;
    rp.clearValueCount   = 2;
    rp.pClearValues      = clears;

    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

    const bool drawWire = wireframe_ && pipelineWire_ && lineCount_ > 0;

    if (indexCount_ > 0 || drawWire) {
        VkViewport vp{0.0f, 0.0f,
                      static_cast<float>(swapExtent_.width),
                      static_cast<float>(swapExtent_.height), 0.0f, 1.0f};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        VkRect2D sc{{0, 0}, swapExtent_};
        vkCmdSetScissor(cmd, 0, 1, &sc);

        // 相机矩阵。Vulkan 的 NDC 是 Y 向下、深度 0..1:
        //   用 perspectiveRH_ZO 拿 0..1 深度, 再把 proj[1][1] 取反翻 Y。
        const glm::vec3 eye     = camera_.Eye();
        const glm::vec3 forward = camera_.Forward();
        const glm::mat4 view = glm::lookAtRH(eye, eye + forward, glm::vec3(0, 1, 0));
        const float aspect = static_cast<float>(swapExtent_.width) /
                             static_cast<float>(swapExtent_.height);
        glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), aspect, projNear_, 20000.0f);
        proj[1][1] *= -1.0f;
        const glm::mat4 vpMat = proj * view;

        // push constant: MVP (64B) + 配色参数 (16B)。配色按相对高度归一,
        // 不再写死 220m —— 否则地形一换高度范围 (预设 / 调试 x10) 就整片变白。
        struct PushData { glm::mat4 mvp; glm::vec4 color; };
        PushData push{vpMat, glm::vec4(colorMinY_, colorMaxY_, colorSnowStart_, 0.0f)};
        vkCmdPushConstants(cmd, pipelineLayout_,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(push), &push);

        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer_, &offset);

        if (drawWire) {
            // 线框: 只画格子边, 露出背景色 —— 和参考图一样, 裂缝一眼能看见。
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineWire_);
            vkCmdBindIndexBuffer(cmd, lineBuffer_, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, lineCount_, 1, 0, 0, 0);
        } else {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
            vkCmdBindIndexBuffer(cmd, indexBuffer_, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, indexCount_, 1, 0, 0, 0);
        }
    }

    vkCmdEndRenderPass(cmd);

    // ---- 截图模式: 把交换链图像拷回一个 CPU 可读的缓冲 ----
    if (wantShot_) {
        VkImageMemoryBarrier b{};
        b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        b.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image               = swapImages_[imageIndex];
        b.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        b.dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &b);

        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent      = {swapExtent_.width, swapExtent_.height, 1};
        vkCmdCopyImageToBuffer(cmd, swapImages_[imageIndex],
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               shotBuffer_, 1, &region);

        // 拷完必须转回 PRESENT_SRC, 否则呈现时布局不匹配 (验证层会报错)。
        VkImageMemoryBarrier b2 = b;
        b2.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b2.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b2.dstAccessMask = 0;
        vkCmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, nullptr, 0, nullptr, 1, &b2);
    }

    return Check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
}

// ---------------------------------------------------------------------------
// 输入回调 (由 GLFW 转发)
// ---------------------------------------------------------------------------

void TerrainWindow::OnCursorPos(double x, double y) {
    if (!hasLastCursor_) {
        lastCursorX_ = x;
        lastCursorY_ = y;
        hasLastCursor_ = true;
        return;
    }
    const double dx = x - lastCursorX_;
    const double dy = y - lastCursorY_;
    lastCursorX_ = x;
    lastCursorY_ = y;
    camera_.OnCursorDelta(dx, dy);
}

void TerrainWindow::OnMouseButton(int button, int action) {
    if (action != GLFW_PRESS) return;

    // 左键捕获鼠标 (进入自由视角), 右键释放。
    // 捕获后光标隐藏并被系统锁定在窗口内, 不会跑到屏幕边缘卡住。
    if (button == GLFW_MOUSE_BUTTON_LEFT && !camera_.Captured()) {
        camera_.SetCaptured(true);
        hasLastCursor_ = false;      // 重新取一次基准, 避免跳变
    } else if (button == GLFW_MOUSE_BUTTON_RIGHT && camera_.Captured()) {
        camera_.SetCaptured(false);
    }
}

bool TerrainWindow::RecreateSwapchain() {
    int w = 0, h = 0;
    while (w == 0 || h == 0) {
        glfwGetFramebufferSize(window_, &w, &h);
        glfwWaitEvents();
    }
    vkDeviceWaitIdle(device_);

    for (auto fb : framebuffers_) vkDestroyFramebuffer(device_, fb, nullptr);
    framebuffers_.clear();
    if (depthView_) { vkDestroyImageView(device_, depthView_, nullptr); depthView_ = VK_NULL_HANDLE; }
    if (depthImage_) { vkDestroyImage(device_, depthImage_, nullptr); depthImage_ = VK_NULL_HANDLE; }
    if (depthMemory_) { vkFreeMemory(device_, depthMemory_, nullptr); depthMemory_ = VK_NULL_HANDLE; }
    for (auto v : swapViews_) vkDestroyImageView(device_, v, nullptr);
    swapViews_.clear();

    if (!CreateSwapchain()) return false;
    if (!CreateImageViews()) return false;
    if (!CreateDepthResources()) return false;
    if (!CreateFramebuffers()) return false;

    framebufferResized_ = false;
    return true;
}

bool TerrainWindow::DrawFrame() {
    vkWaitForFences(device_, 1, &inFlight_[currentFrame_], VK_TRUE, UINT64_MAX);

    uint32_t imageIndex = 0;
    VkResult acquire = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX,
                                             imageAvailable_[currentFrame_],
                                             VK_NULL_HANDLE, &imageIndex);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
        return RecreateSwapchain() && DrawFrame();
    }
    if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) {
        return Check(acquire, "vkAcquireNextImageKHR");
    }

    vkResetFences(device_, 1, &inFlight_[currentFrame_]);
    vkResetCommandBuffer(commandBuffers_[currentFrame_], 0);
    if (!RecordCommandBuffer(commandBuffers_[currentFrame_], imageIndex)) return false;

    VkSubmitInfo submit{};
    submit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    VkSemaphore waitSems[]      = {imageAvailable_[currentFrame_]};
    VkPipelineStageFlags waits[] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
    submit.waitSemaphoreCount   = 1;
    submit.pWaitSemaphores      = waitSems;
    submit.pWaitDstStageMask    = waits;
    submit.commandBufferCount   = 1;
    submit.pCommandBuffers      = &commandBuffers_[currentFrame_];
    VkSemaphore signalSems[]    = {renderFinished_[imageIndex]};
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores    = signalSems;

    if (!Check(vkQueueSubmit(graphicsQueue_, 1, &submit, inFlight_[currentFrame_]), "vkQueueSubmit")) return false;

    VkPresentInfoKHR pi{};
    pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = signalSems;
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &swapchain_;
    pi.pImageIndices      = &imageIndex;

    const auto presT0 = std::chrono::steady_clock::now();
    const VkResult present = vkQueuePresentKHR(presentQueue_, &pi);
    presentMsAccum_ += std::chrono::duration<float, std::milli>(
        std::chrono::steady_clock::now() - presT0).count();
    if (present == VK_ERROR_OUT_OF_DATE_KHR || present == VK_SUBOPTIMAL_KHR || framebufferResized_) {
        RecreateSwapchain();
    } else if (present != VK_SUCCESS) {
        return Check(present, "vkQueuePresentKHR");
    }

    currentFrame_ = (currentFrame_ + 1) % kFramesInFlight;
    return true;
}

// ---------------------------------------------------------------------------
// 截图 (用于自动化验证)
// ---------------------------------------------------------------------------

bool TerrainWindow::WriteScreenshot(VkDeviceMemory mem, uint32_t w, uint32_t h,
                                    const std::string& path) const {
    void* p = nullptr;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(w) * h * 4;
    if (!Check(vkMapMemory(device_, mem, 0, bytes, 0, &p), "vkMapMemory(screenshot)")) return false;

    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);

    std::ofstream f(path, std::ios::binary);
    if (!f) { vkUnmapMemory(device_, mem); Fail("打不开截图输出文件: " + path); return false; }
    f << "P6\n" << w << " " << h << "\n255\n";

    // 交换链格式通常是 BGRA, 而 PPM 要 RGB, 需要交换 R/B。
    const bool bgra = (swapFormat_ == VK_FORMAT_B8G8R8A8_UNORM ||
                       swapFormat_ == VK_FORMAT_B8G8R8A8_SRGB);
    const auto* src = static_cast<const uint8_t*>(p);
    std::vector<uint8_t> row(static_cast<size_t>(w) * 3);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t* px = src + (static_cast<VkDeviceSize>(y) * w + x) * 4;
            row[x * 3 + 0] = bgra ? px[2] : px[0];
            row[x * 3 + 1] = px[1];
            row[x * 3 + 2] = bgra ? px[0] : px[2];
        }
        f.write(reinterpret_cast<const char*>(row.data()),
                static_cast<std::streamsize>(row.size()));
    }
    vkUnmapMemory(device_, mem);
    std::printf("  截图已写出: %s\n", path.c_str());
    return true;
}

// ---------------------------------------------------------------------------
// Run
// ---------------------------------------------------------------------------

#ifndef NDEBUG
// ---------------------------------------------------------------------------
// Debug 专用: 预设地形类型 (草原/丘陵/山地) + 尺度实验
//   地形类型 -> terrain_gen 同一套生成器 + 自检, 512x512 覆盖窗口的 8192m 世界;
//   尺度实验 -> 高度 x10, 人物视高 x0.1。
//   Release 构建不编译这些代码。
// ---------------------------------------------------------------------------
void TerrainWindow::DebugApplyPresetTerrain() {
    using namespace vte::terrain;
    static const TerrainPresetKind kinds[3] = {
        TerrainPresetKind::Grassland, TerrainPresetKind::Hills, TerrainPresetKind::Mountains};
    const TerrainPresetKind kind = kinds[std::clamp(debugType_, 1, 3) - 1];

    // 等后台把旧地形建完 (它可能在读旧的高度场/四叉树), 顺便扔掉旧结果
    for (;;) {
        bool idle = false;
        {
            std::lock_guard<std::mutex> lk(jobMutex_);
            idle = !jobPending_ && !workerBusy_.load();
        }
        if (idle) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    {
        std::lock_guard<std::mutex> lk(resultMutex_);
        resultReady_ = false;
        resultBatch_ = terrain::BatchMesh{};
    }

    GenConfig gc;
    gc.kind = kind;
    gc.seed = cfg_.seed;
    gc.resolution = 512;
    gc.worldSize = quadtreeCfg_.worldSize;
    gc.maxAttempts = 20;

    std::printf("  [Debug] 生成预设地形: %s ...\n", PresetSpecOf(kind).label);
    std::fflush(stdout);
    const auto t0 = std::chrono::steady_clock::now();
    const GenResult r = GenerateTerrainPreset(gc);
    const float ms = std::chrono::duration<float, std::milli>(
        std::chrono::steady_clock::now() - t0).count();

    debugMap_ = std::make_unique<Heightmap>(r.map);
    if (debugScale_) {
        for (float& h : debugMap_->heights) h *= 10.0f;   // 山放大 10 倍
    }

    // 配色按这张地形的实际高度范围归一: 草原/丘陵不下雪, 山地只在最高 15% 有雪
    colorMinY_      = debugMap_->Min();
    colorMaxY_      = debugMap_->Max();
    colorSnowStart_ = (kind == TerrainPresetKind::Mountains) ? 0.85f : 2.0f;

    quadtreeCfg_.minHeight = debugMap_->Min() - 20.0f;
    quadtreeCfg_.maxHeight = debugMap_->Max() + 20.0f;
    field_.SetHeightmap(debugMap_.get());
    quadtree_ = std::make_unique<terrain::QuadtreeLod>(field_, quadtreeCfg_);

    // 把相机轻轻放到当前 XZ 的地表上方 (别埋进山里), 人小到 1/10 时视高 0.18m
    const glm::vec3 eye = camera_.Eye();
    const float gy = field_.Height(eye.x, eye.z);
    camera_.SetEyeHeight(debugScale_ ? 0.18f : 1.8f);
    camera_.Teleport(glm::vec3(eye.x, gy + 250.0f, eye.z));
    lastRebuildPos_ = glm::vec3(99999.0f);

    terrainLabel_ = std::string(PresetSpecOf(kind).label) +
                    (debugScale_ ? " x10/人x0.1" : "");
    std::printf("  [Debug] 地形类型: %s  %s  相对高差 %.0f m  平均坡度 %.1f°  生成 %.0f ms\n",
                PresetSpecOf(kind).label, r.ok ? "PASS" : "FAIL",
                static_cast<double>(debugMap_->Max() - debugMap_->Min()),
                static_cast<double>(r.stats.slopeMeanDeg), static_cast<double>(ms));
    std::fflush(stdout);
}
#endif

int TerrainWindow::Run() {
    vte::util::EnableUtf8Console();

#ifndef NDEBUG
    std::cout << "\n  *** 警告: 当前是 Debug 构建 ***\n"
                 "  Debug 构建自带调试功能: 预设地形类型 (按 T 切换 草原/丘陵/山地) +\n"
                 "  尺度实验 (地形高度 x10, 人物视高 x0.1)。Release 构建没有这些。\n"
                 "  要流畅漫游请用 Release: cmake --build --preset release-check\n\n";
#endif
    std::cout << "=========================================================\n";
    std::cout << " VulkanTerrainEngine - 实时地形\n";
    std::cout << "=========================================================\n\n";

    if (!InitWindow()) return 1;

    // --wireframe: 一启动就是线框, 方便直接截图对齐检查接缝
    if (cfg_.wireframe) {
        wireframe_ = true;
        std::cout << "  线框模式: 开 (窗口里按 G 切换)\n";
    }

    // 地形参数 (与 terrain_test 的默认值一致, 便于对比两边画面)
    terrain::TerrainParams tp;
    tp.seed = cfg_.seed;
    field_ = terrain::HeightField(tp);

    // 默认噪声地形的配色范围 (与旧行为一致: 0..amplitude, 雪线 0.78)
    colorMinY_ = 0.0f;
    colorMaxY_ = tp.amplitude;
    colorSnowStart_ = 0.78f;

    quadtreeCfg_.worldMinX = -4096.0f;
    quadtreeCfg_.worldMinZ = -4096.0f;
    quadtreeCfg_.worldSize = 8192.0f;
    quadtreeCfg_.maxDepth  = 10;
    quadtreeCfg_.maxLod    = 4;
    quadtreeCfg_.maxCellPixels = 6.0f;
    quadtreeCfg_.maxRenderDistance = 3500.0f;
    quadtreeCfg_.minHeight = -100.0f;
    quadtreeCfg_.maxHeight = tp.amplitude + 100.0f;
    quadtreeCfg_.maxChunks = 8000;
    quadtree_ = std::make_unique<terrain::QuadtreeLod>(field_, quadtreeCfg_);

    meshCfg_.quadsPerSide = (1 << quadtreeCfg_.maxLod);
    meshCfg_.maxLod       = quadtreeCfg_.maxLod;
    meshCfg_.lodGap       = 1;
    meshBuilder_ = std::make_unique<terrain::QuadMeshBuilder>(field_, meshCfg_);

    // 相机: 转向 / 移动 / 跳跃 / 鼠标捕获 / IME 屏蔽
    {
        CameraConfig cc;
        cc.startPos   = glm::vec3(0.0f, 300.0f, -1600.0f);
        cc.startPitch = -0.20f;
        if (cfg_.hasCamera) {
            cc.startPos   = glm::vec3(cfg_.camX, cfg_.camY, cfg_.camZ);
            cc.startYaw   = glm::radians(cfg_.yawDeg);
            cc.startPitch = glm::radians(cfg_.pitchDeg);
            std::printf("  相机: %.0f,%.0f,%.0f  yaw %.1f°  pitch %.1f°\n",
                        static_cast<double>(cfg_.camX), static_cast<double>(cfg_.camY),
                        static_cast<double>(cfg_.camZ),
                        static_cast<double>(cfg_.yawDeg), static_cast<double>(cfg_.pitchDeg));
        }
        camera_.Init(window_, cc, &field_);
        camera_.SetAutoOrbit(cfg_.autoOrbit);
    }

#ifndef NDEBUG
    // ---- Debug 专用: 地形类型 (草原/丘陵/山地) + 尺度实验 (高度 x10, 人 x0.1) ----
    debugScale_   = cfg_.scaleTest;
    debugEnabled_ = true;
    debugType_    = 2;                        // 默认丘陵
    if (!cfg_.terrainType.empty()) {
        terrain::TerrainPresetKind k = terrain::TerrainPresetKind::Hills;
        if (cfg_.terrainType == "noise" || cfg_.terrainType == "default" || cfg_.terrainType == "默认") {
            debugEnabled_ = false;            // 旧噪声地形
        } else if (terrain::ParsePresetName(cfg_.terrainType, k)) {
            debugType_ = (k == terrain::TerrainPresetKind::Grassland) ? 1
                       : (k == terrain::TerrainPresetKind::Hills ? 2 : 3);
        } else {
            std::printf("  [Debug] 未知地形类型 %s, 用 hills\n", cfg_.terrainType.c_str());
        }
    }
    if (debugEnabled_) {
        DebugApplyPresetTerrain();
        if (debugScale_) projNear_ = 0.05f;   // 视高只有 0.18m, 近裁面必须跟着变小
    } else {
        terrainLabel_ = "默认";
    }
#endif

    // 网格生成放到后台线程, 渲染线程不再被重建阻塞。
    worker_ = std::thread(&TerrainWindow::WorkerLoop, this);

    if (!InitVulkan()) return 1;

    commandBuffers_.resize(kFramesInFlight);
    VkCommandBufferAllocateInfo ai{};
    ai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool        = commandPool_;
    ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = static_cast<uint32_t>(commandBuffers_.size());
    if (!Check(vkAllocateCommandBuffers(device_, &ai, commandBuffers_.data()), "vkAllocateCommandBuffers")) return 1;

    // 首帧就把地形建好
    RebuildTerrainIfNeeded(/*force=*/true);
    lastFrameTime_ = std::chrono::steady_clock::now();
    lastRebuildTime_ = lastFrameTime_;

    if (!cfg_.screenshotPath.empty()) {
        // ---- 截图模式: 渲染一帧, 拷回 CPU, 写 PPM 后退出 ----
        // 这样不需要人看窗口就能验证渲染链路是否正常。
        const VkDeviceSize shotBytes =
            static_cast<VkDeviceSize>(swapExtent_.width) * swapExtent_.height * 4;
        if (!CreateBuffer(shotBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          shotBuffer_, shotMemory_)) {
            return 1;
        }
        wantShot_ = true;

        if (!DrawFrame()) return 1;
        vkDeviceWaitIdle(device_);
        const bool ok = WriteScreenshot(shotMemory_, swapExtent_.width, swapExtent_.height,
                                        cfg_.screenshotPath);
        return ok ? 0 : 1;
    }

    std::cout << "\n  操作: W/A/S/D 平移, Q/E 升降, 按住右键拖拽转视角\n";
    std::cout << "        Shift 加速, Esc 退出, G 线框, H 标题栏\n";
#ifndef NDEBUG
    std::cout << "        [Debug] T 切换地形类型 (草原/丘陵/山地), 当前: " << terrainLabel_ << "\n";
#endif
    std::cout << "\n";

    while (!glfwWindowShouldClose(window_)) {
        glfwPollEvents();

        // Esc: 先释放鼠标捕获, 再按一次才退出 (和老项目一致, 避免误触直接关窗)
        const bool escDown = glfwGetKey(window_, GLFW_KEY_ESCAPE) == GLFW_PRESS;
        if (escDown && !escWasDown_) {
            if (camera_.Captured()) {
                camera_.SetCaptured(false);
            } else {
                break;
            }
        }
        escWasDown_ = escDown;

        // H: 切换 HUD (窗口标题上的状态行)
        const bool hudDown = glfwGetKey(window_, GLFW_KEY_H) == GLFW_PRESS;
        if (hudDown && !hudToggleWasDown_) hudVisible_ = !hudVisible_;
        hudToggleWasDown_ = hudDown;

        // G: 切换线框 / 实体
        const bool wireDown = glfwGetKey(window_, GLFW_KEY_G) == GLFW_PRESS;
        if (wireDown && !wireToggleWasDown_) {
            wireframe_ = !wireframe_;
            std::cout << "  线框: " << (wireframe_ ? "开" : "关") << "\n";
        }
        wireToggleWasDown_ = wireDown;

#ifndef NDEBUG
        // T: 循环切换地形类型 (草原 -> 丘陵 -> 山地) —— 仅 Debug 构建
        const bool typeDown = glfwGetKey(window_, GLFW_KEY_T) == GLFW_PRESS;
        if (typeDown && !typeToggleWasDown_) {
            debugEnabled_ = true;
            debugType_ = (debugType_ % 3) + 1;
            DebugApplyPresetTerrain();
            if (debugScale_) projNear_ = 0.05f;
            RebuildTerrainIfNeeded(/*force=*/true);
        }
        typeToggleWasDown_ = typeDown;
#endif

        const auto now = std::chrono::steady_clock::now();
        const float dt = std::min(
            std::chrono::duration<float>(now - lastFrameTime_).count(), 0.1f);
        lastFrameTime_ = now;

        const auto camT0 = std::chrono::steady_clock::now();
        camera_.Update(dt);
        submitMsAccum_ += std::chrono::duration<float, std::milli>(
            std::chrono::steady_clock::now() - camT0).count();
        RebuildTerrainIfNeeded(false);

        if (!DrawFrame()) return 1;
        ++frameCounter_;

        // 每秒打印一次 FPS —— 用来客观判断有没有卡顿。
        ++fpsFrames_;
        const auto nowFps = std::chrono::steady_clock::now();
        const float fpsDt = std::chrono::duration<float>(nowFps - fpsWindowStart_).count();
        if (fpsDt >= 1.0f) {
            const float fps = static_cast<float>(fpsFrames_ / fpsDt);
            const float frames = static_cast<float>(std::max(1u, fpsFrames_));
            std::printf("  FPS %5.1f  等GPU %5.1fms  更新 %4.2fms  呈现 %5.1fms  (%.0f, %.0f, %.0f)%s\n",
                        static_cast<double>(fps),
                        static_cast<double>(waitMsAccum_ / frames),
                        static_cast<double>(submitMsAccum_ / frames),
                        static_cast<double>(presentMsAccum_ / frames),
                        static_cast<double>(camera_.Eye().x),
                        static_cast<double>(camera_.Eye().y),
                        static_cast<double>(camera_.Eye().z),
                        camera_.Flying() ? "  [飞行]" : "  [走路]");
            std::fflush(stdout);

            // 窗口标题当 HUD: 不需要字体图集, 但状态一目了然。
            if (hudVisible_) {
                char title[256];
                std::snprintf(title, sizeof(title),
                              "VulkanTerrainEngine | FPS %.0f | 相机 %.0f,%.0f,%.0f | 地面 %.0f | %s%s | 鼠标 %s | %s | 地形 %s",
                              static_cast<double>(fps),
                              static_cast<double>(camera_.Eye().x),
                              static_cast<double>(camera_.Eye().y),
                              static_cast<double>(camera_.Eye().z),
                              static_cast<double>(camera_.GroundHeight()),
                              camera_.Flying() ? "飞行" : "走路",
                              camera_.OnGround() ? "(着地)" : "",
                              camera_.Captured() ? "已捕获" : "自由",
                              wireframe_ ? "线框" : "实体",
                              terrainLabel_.c_str());
                glfwSetWindowTitle(window_, title);
            } else {
                glfwSetWindowTitle(window_, cfg_.title.c_str());
            }

            fpsFrames_ = 0;
            fpsWindowStart_ = nowFps;
        }
    }

    vkDeviceWaitIdle(device_);
    std::cout << "\n关闭完毕, 共渲染 " << frameCounter_ << " 帧。\n";
    return 0;
}

bool TerrainWindow::InitVulkan() {
    if (!CreateInstance()) return false;
    if (!CreateSurface()) return false;
    if (!PickPhysicalDevice()) return false;
    if (!CreateLogicalDevice()) return false;
    if (!CreateSwapchain()) return false;
    if (!CreateImageViews()) return false;
    if (!CreateRenderPass()) return false;
    if (!CreateDescriptorlessPipeline()) return false;
    if (!CreateDepthResources()) return false;
    if (!CreateFramebuffers()) return false;
    if (!CreateCommandPool()) return false;
    if (!CreateSyncObjects()) return false;
    if (!CreateTerrainBuffers()) return false;
    return true;
}


void TerrainWindow::Shutdown() {
    // 【必须最先做】停掉后台网格线程。
    //   * 它还在读 quadtree_ / meshBuilder_ / field_, 不能比它们先销毁;
    //   * 更要紧的是: std::thread 析构时若 joinable() 仍为 true, C++ 标准规定
    //     会调用 std::terminate() -> abort()。症状是进程退出码 0xC0000409,
    //     而且崩溃点看着"在析构函数之后", 极难定位。
    if (worker_.joinable()) {
        {
            std::lock_guard<std::mutex> lk(jobMutex_);
            jobQuit_ = true;
        }
        jobCv_.notify_all();
        worker_.join();
    }

    camera_.Shutdown();   // 恢复光标、解除捕获 (必须在窗口销毁前)
    if (device_ != VK_NULL_HANDLE) vkDeviceWaitIdle(device_);

    DestroyBuffer(shotBuffer_, shotMemory_, shotCapacity_);
    DestroyBuffer(vertexBuffer_, vertexMemory_, vertexCapacity_);
    DestroyBuffer(indexBuffer_, indexMemory_, indexCapacity_);
    DestroyBuffer(lineBuffer_, lineMemory_, lineCapacity_);

    if (device_ != VK_NULL_HANDLE) {
        for (uint32_t i = 0; i < kFramesInFlight; ++i) {
            if (imageAvailable_[i]) vkDestroySemaphore(device_, imageAvailable_[i], nullptr);
            if (inFlight_[i])       vkDestroyFence(device_, inFlight_[i], nullptr);
        }
        for (auto s : renderFinished_) if (s) vkDestroySemaphore(device_, s, nullptr);
        renderFinished_.clear();

        if (commandPool_) vkDestroyCommandPool(device_, commandPool_, nullptr);
        for (auto fb : framebuffers_) vkDestroyFramebuffer(device_, fb, nullptr);
        framebuffers_.clear();
        if (depthView_)  vkDestroyImageView(device_, depthView_, nullptr);
        if (depthImage_) vkDestroyImage(device_, depthImage_, nullptr);
        if (depthMemory_) vkFreeMemory(device_, depthMemory_, nullptr);
        for (auto v : swapViews_) vkDestroyImageView(device_, v, nullptr);
        swapViews_.clear();
        if (pipelineWire_)   vkDestroyPipeline(device_, pipelineWire_, nullptr);
        if (pipeline_)       vkDestroyPipeline(device_, pipeline_, nullptr);
        if (pipelineLayout_) vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        if (renderPass_)     vkDestroyRenderPass(device_, renderPass_, nullptr);
        if (swapchain_)      vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }

    if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
    if (debugMessenger_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        auto destroyFn = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroyFn) destroyFn(instance_, debugMessenger_, nullptr);
    }
    if (instance_ != VK_NULL_HANDLE) { vkDestroyInstance(instance_, nullptr); instance_ = VK_NULL_HANDLE; }
    if (window_) { glfwDestroyWindow(window_); window_ = nullptr; glfwTerminate(); }
    std::fflush(stderr);
}

}  // namespace

int RunTerrainWindow(const TerrainWindowConfig& config) {
    int rc = 0;
    {
        TerrainWindow app(config);
        rc = app.Run();
    }
    return rc;
}

}  // namespace vte::vk
