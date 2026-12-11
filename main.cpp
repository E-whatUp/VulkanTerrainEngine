// ============================================================================
//  VulkanTerrainEngine - Vulkan + GLFW 环境验证程序
// ----------------------------------------------------------------------------
//  目的: 在写任何地形代码之前, 证明整条链路真的通:
//        GLFW 静态库 -> Vulkan loader -> 物理设备 -> 队列 -> 交换链 -> 窗口/表面
//
//  针对本机实测结果做的关键设计:
//    1) 显卡 (AMD RX Vega 10) 只支持 Vulkan 1.2.133, 而 SDK 头文件是 1.4.357。
//       所以这里刻意用 VK_API_VERSION_1_0 请求实例, 保证任何机器都能起来;
//       然后在运行时读取设备的真实 apiVersion 并打印出来。
//       千万不要写死 VK_API_VERSION_1_4, 否则 vkCreateInstance 会直接
//       返回 VK_ERROR_INCOMPATIBLE_DRIVER。
//    2) MSVC 19.51 不认 /std:c++23 (会静默退回 C++14), 所以工程用 C++20。
// ============================================================================

// 注意: 官方 GLFW 的 bin 分发包里没有 glfw3_config.h (那是构建时生成的),
// 所以 glfw3.h 中依赖 GLFW_INCLUDE_VULKAN 的分支不会生效。
// 必须自己显式包含 vulkan.h, 顺序在 glfw3.h 之前。
#include <vulkan/vulkan.h>
#include <GLFW/glfw3.h>

#include <vte/util/console_utf8.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kWindowWidth  = 1280;
constexpr uint32_t kWindowHeight = 720;
const char* const  kWindowTitle  = "VulkanTerrainEngine - Vulkan + GLFW smoke test";

// ---------------------------------------------------------------------------
// 把 VkPhysicalDeviceProperties 里的版本号拆成 major.minor.patch
// ---------------------------------------------------------------------------
std::string VersionToString(uint32_t version) {
    return std::to_string(VK_VERSION_MAJOR(version)) + "." +
           std::to_string(VK_VERSION_MINOR(version)) + "." +
           std::to_string(VK_VERSION_PATCH(version));
}

// ---------------------------------------------------------------------------
// 队列族: 既支持图形, 又能往这个表面呈现
// ---------------------------------------------------------------------------
struct QueueFamilyIndices {
    uint32_t graphics = UINT32_MAX;
    uint32_t present  = UINT32_MAX;
    bool Complete() const { return graphics != UINT32_MAX && present != UINT32_MAX; }
};

QueueFamilyIndices FindQueueFamilies(VkPhysicalDevice device, VkSurfaceKHR surface) {
    QueueFamilyIndices indices;

    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());

    std::cout << "  队列族数量: " << count << "\n";

    for (uint32_t i = 0; i < count; ++i) {
        const bool hasGraphics = (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;

        VkBool32 supportsPresent = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &supportsPresent);

        std::cout << "    [族 " << i << "] 队列数=" << families[i].queueCount
                  << " 图形=" << (hasGraphics ? "是" : "否")
                  << " 呈现=" << (supportsPresent ? "是" : "否") << "\n";

        if (hasGraphics && indices.graphics == UINT32_MAX) {
            indices.graphics = i;
        }
        if (supportsPresent && indices.present == UINT32_MAX) {
            indices.present = i;
        }
    }
    return indices;
}

// ---------------------------------------------------------------------------
// 交换链支持情况: 至少要有一个格式和一个呈现模式
// ---------------------------------------------------------------------------
bool CheckSwapchainAdequate(VkPhysicalDevice device, VkSurfaceKHR surface) {
    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &formatCount, nullptr);

    uint32_t modeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &modeCount, nullptr);

    std::cout << "  表面格式数量: " << formatCount << "\n";
    std::cout << "  呈现模式数量: " << modeCount << "\n";

    return formatCount > 0 && modeCount > 0;
}

// ---------------------------------------------------------------------------
// 调试回调: 让验证层的问题直接打到控制台
// ---------------------------------------------------------------------------
VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT /*types*/,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void* /*user*/) {
    const char* tag = "信息";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)        tag = "错误";
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) tag = "警告";

    std::cerr << "  [验证层/" << tag << "] " << (data && data->pMessage ? data->pMessage : "(null)")
              << "\n";
    return VK_FALSE;  // 不中止调用
}

// 判断某个层是否真的可用 (不能盲目启用, 否则 vkCreateInstance 会失败)
bool LayerAvailable(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (const auto& l : layers) {
        if (std::strcmp(l.layerName, name) == 0) return true;
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    // 控制台默认是 GBK(936), 不改的话中文全是乱码。
    vte::util::EnableUtf8Console();

    // 默认跑完等用户按 Esc; 加 --no-wait 跳过 (脚本/CI 用)。
    bool noWait = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--no-wait") == 0) noWait = true;
    }

    std::cout << "=========================================================\n";
    std::cout << " VulkanTerrainEngine 环境验证\n";
    std::cout << "=========================================================\n\n";

    // -----------------------------------------------------------------------
    // 步骤 1: 初始化 GLFW
    // -----------------------------------------------------------------------
    std::cout << "[1/6] 初始化 GLFW ...\n";

    if (glfwInit() != GLFW_TRUE) {
        const char* desc = nullptr;
        const int   code = glfwGetError(&desc);
        std::cerr << "  GLFW 初始化失败! 错误码=" << code
                  << " 说明=" << (desc ? desc : "(无)") << "\n";
        return 1;
    }
    std::cout << "  GLFW 运行时版本: " << glfwGetVersionString() << "\n";

    // 明确告诉 GLFW 我们不用 OpenGL; 否则它可能去加载 GL 上下文
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);

    GLFWwindow* window =
        glfwCreateWindow(static_cast<int>(kWindowWidth),
                         static_cast<int>(kWindowHeight),
                         kWindowTitle, nullptr, nullptr);
    if (window == nullptr) {
        const char* desc = nullptr;
        const int   code = glfwGetError(&desc);
        std::cerr << "  创建窗口失败! 错误码=" << code
                  << " 说明=" << (desc ? desc : "(无)") << "\n";
        glfwTerminate();
        return 1;
    }
    std::cout << "  窗口已创建: " << kWindowWidth << "x" << kWindowHeight << "\n";

    // -----------------------------------------------------------------------
    // 步骤 2: 检查 GLFW 需要的 Vulkan 实例扩展
    // -----------------------------------------------------------------------
    std::cout << "\n[2/6] 查询 GLFW 需要的 Vulkan 扩展 ...\n";

    uint32_t glfwExtCount   = 0;
    const char** glfwExts   = glfwGetRequiredInstanceExtensions(&glfwExtCount);
    if (glfwExts == nullptr || glfwExtCount == 0) {
        std::cerr << "  GLFW 未返回任何 Vulkan 扩展 —— 系统 Vulkan loader 可能不可用。\n";
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }
    std::vector<const char*> extensions(glfwExts, glfwExts + glfwExtCount);
    for (uint32_t i = 0; i < glfwExtCount; ++i) {
        std::cout << "  - " << glfwExts[i] << "\n";
    }

    // -----------------------------------------------------------------------
    // 步骤 3: 创建 VkInstance
    // -----------------------------------------------------------------------
    std::cout << "\n[3/6] 创建 VkInstance ...\n";

    VkApplicationInfo appInfo{};
    appInfo.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName   = "VulkanTerrainEngine";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.pEngineName        = "VulkanTerrainEngine";
    appInfo.engineVersion      = VK_MAKE_VERSION(0, 1, 0);
    // 关键: 用 1.0 请求, 兼容性最好。设备真实能力下面会单独打印。
    appInfo.apiVersion         = VK_API_VERSION_1_0;

    VkInstanceCreateInfo createInfo{};
    createInfo.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pApplicationInfo        = &appInfo;
    createInfo.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
    createInfo.ppEnabledExtensionNames = extensions.data();

    // 验证层: 只在真的装了的情况下启用
    const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";
    std::vector<const char*> layers;
    if (LayerAvailable(kValidationLayer)) {
        layers.push_back(kValidationLayer);
        std::cout << "  验证层可用, 已启用: " << kValidationLayer << "\n";
    } else {
        std::cout << "  验证层不可用, 跳过 (不影响验证程序运行)\n";
    }
    createInfo.enabledLayerCount   = static_cast<uint32_t>(layers.size());
    createInfo.ppEnabledLayerNames = layers.data();

    VkInstance instance = VK_NULL_HANDLE;
    VkResult   result   = vkCreateInstance(&createInfo, nullptr, &instance);
    if (result != VK_SUCCESS) {
        std::cerr << "  vkCreateInstance 失败! VkResult=" << result << "\n";
        std::cerr << "  常见原因:\n";
        std::cerr << "    -42 (VK_ERROR_INCOMPATIBLE_DRIVER): 请求的 apiVersion 高于驱动支持的上限\n";
        std::cerr << "    -9  (VK_ERROR_EXTENSION_NOT_PRESENT): 缺少必需扩展\n";
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }
    std::cout << "  VkInstance 创建成功。\n";

    // -----------------------------------------------------------------------
    // 步骤 4: 枚举物理设备, 打印真实能力
    // -----------------------------------------------------------------------
    std::cout << "\n[4/6] 枚举物理设备 ...\n";

    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(instance, &deviceCount, nullptr);
    if (deviceCount == 0) {
        std::cerr << "  没有找到任何支持 Vulkan 的物理设备。\n";
        std::cerr << "  请确认显卡驱动正常 (可在命令行运行 vulkaninfoSDK 查看)。\n";
        vkDestroyInstance(instance, nullptr);
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(instance, &deviceCount, devices.data());
    std::cout << "  物理设备数量: " << deviceCount << "\n";

    for (uint32_t i = 0; i < deviceCount; ++i) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(devices[i], &props);

        const char* typeName = "其他";
        switch (props.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: typeName = "集成显卡"; break;
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   typeName = "独立显卡"; break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    typeName = "虚拟显卡"; break;
            case VK_PHYSICAL_DEVICE_TYPE_CPU:            typeName = "CPU 软件实现"; break;
            default: break;
        }

        std::cout << "\n  --- 设备 " << i << " ---\n";
        std::cout << "    名称:            " << props.deviceName << "\n";
        std::cout << "    类型:            " << typeName << "\n";
        std::cout << "    设备支持 API:    " << VersionToString(props.apiVersion) << "\n";
        std::cout << "    驱动版本:        " << VersionToString(props.driverVersion) << "\n";
        std::cout << "    厂商 ID:         " << props.vendorID << "\n";
        std::cout << "    设备 ID:         " << props.deviceID << "\n";

        // 对照: 我们请求的是 1.0, 设备上限是多少?
        std::cout << "    (本程序请求的实例 API 版本: " << VersionToString(appInfo.apiVersion)
                  << ")\n";
    }

    VkPhysicalDevice physicalDevice = devices[0];
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(physicalDevice, &props);
        std::cout << "\n  选用设备 0: " << props.deviceName << "\n";
    }

    // -----------------------------------------------------------------------
    // 步骤 5: 创建窗口表面
    // -----------------------------------------------------------------------
    std::cout << "\n[5/6] 创建窗口表面 (VkSurfaceKHR) ...\n";

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    result = glfwCreateWindowSurface(instance, window, nullptr, &surface);
    if (result != VK_SUCCESS) {
        std::cerr << "  glfwCreateWindowSurface 失败! VkResult=" << result << "\n";
        vkDestroyInstance(instance, nullptr);
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }
    std::cout << "  表面创建成功。\n";

    // -----------------------------------------------------------------------
    // 步骤 6: 队列族 + 交换链能力
    // -----------------------------------------------------------------------
    std::cout << "\n[6/6] 检查队列族与交换链支持 ...\n";

    const QueueFamilyIndices indices = FindQueueFamilies(physicalDevice, surface);
    const bool swapchainOk           = CheckSwapchainAdequate(physicalDevice, surface);

    std::cout << "\n";
    std::cout << "=========================================================\n";
    if (indices.Complete() && swapchainOk) {
        std::cout << " 全部检查通过 —— 环境可用于开发\n";
    } else {
        std::cout << " 检查未全部通过\n";
        if (!indices.Complete()) std::cout << "   - 找不到满足 图形+呈现 的队列族\n";
        if (!swapchainOk)        std::cout << "   - 交换链支持不足 (无格式或无呈现模式)\n";
    }
    std::cout << "=========================================================\n";

    // -----------------------------------------------------------------------
    // 暂停, 等用户看完输出
    // -----------------------------------------------------------------------
    // 从 VS 里按 F5 运行时, 程序跑完会立刻退出, 控制台窗口一闪而过, 输出根本
    // 看不到。所以这里进一个事件循环, 等用户按 Esc (或点窗口关闭按钮)。
    //
    // 用 glfwWaitEvents 而不是 glfwPollEvents: 后者会把一个 CPU 核心跑满,
    // 前者在没有事件时挂起线程, 几乎不占 CPU。
    //
    // 命令行加 --no-wait 可跳过等待, 便于脚本/CI 自动运行。
    if (!noWait) {
        std::cout << "\n按 Esc 退出 (或点窗口右上角的关闭按钮)\n";
        std::cout.flush();

        while (glfwWindowShouldClose(window) == GLFW_FALSE) {
            glfwWaitEvents();
            if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS) break;
        }
    }

    // -----------------------------------------------------------------------
    // 清理 (逆序)
    // -----------------------------------------------------------------------
    vkDestroySurfaceKHR(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
    glfwDestroyWindow(window);
    glfwTerminate();

    std::cout << "\n资源已全部释放, 正常退出。\n";
    return (indices.Complete() && swapchainOk) ? 0 : 2;
}
