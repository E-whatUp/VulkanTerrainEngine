// ============================================================================
//  vulkan_terrain —— 实时地形窗口
// ----------------------------------------------------------------------------
//  这个 main 只负责解析参数, 真正的工作都在 vte::vk::RunTerrainWindow 里。
//
//  用法:
//    vulkan_terrain                      打开窗口, 实时漫游
//    vulkan_terrain --seed 42            换地形
//    vulkan_terrain --screenshot out.ppm 离屏渲染一帧并写出 (不需要看窗口)
// ============================================================================

#include <vte/util/console_utf8.h>
#include <vte/vk/vulkan_renderer.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <shellapi.h>
#endif

namespace {

// 读宽字符命令行再转 UTF-8 —— PowerShell 5.1 会把中文参数按 GBK 塞进 argv,
// 和程序里的 UTF-8 字符串对不上 (terrain_gen 已经踩过这个坑)。
#ifdef _WIN32
std::vector<std::string> GetUtf8Args() {
    std::vector<std::string> out;
    int n = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!wargv) return out;
    for (int i = 0; i < n; ++i) {
        const int len = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s;
        if (len > 0) {
            s.resize(static_cast<size_t>(len - 1));
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), len, nullptr, nullptr);
        }
        out.push_back(std::move(s));
    }
    LocalFree(wargv);
    return out;
}
#endif

void PrintUsage() {
    std::cout <<
        "用法: vulkan_terrain [选项]\n"
        "  --seed N          地形种子 (默认 1337)\n"
        "  --width N         窗口宽度 (默认 1280)\n"
        "  --height N        窗口高度 (默认 720)\n"
        "  --shaders DIR     着色器 (.spv) 目录 (默认: 可执行文件所在目录)\n"
        "  --screenshot PATH 离屏渲染一帧写到 PATH (PPM), 不显示窗口\n"
        "  --autospin        自动漫游 (不用键鼠), 用于测帧率\n"
        "  --wireframe       线框模式 (窗口里按 G 切换)\n"
        "  --cam X,Y,Z       起始相机位置 (复现某个视角时用)\n"
        "  --yaw DEG         起始水平朝向: 0=+Z, 90=+X\n"
        "  --pitch DEG       起始俯仰角: 负=向下看\n"
        "  --type NAME       [仅 Debug] 地形类型: grassland/hills/mountains\n"
        "                    (或 草原/丘陵/山地; noise=旧的噪声地形; 窗口里按 T 切换)\n"
        "  --scale 0|1       [仅 Debug] 尺度实验: 地形高度 x10, 人物视高 x0.1 (默认 1)\n"
        "  --help            显示本帮助\n"
        "\n"
        "窗口内操作:\n"
        "  W/A/S/D  平移     Q/E  升降     按住右键拖拽转视角\n"
        "  Shift    加速     Esc  退出     G  线框\n";
}

}  // namespace

int main(int argc, char** argv) {
    vte::util::EnableUtf8Console();

    vte::vk::TerrainWindowConfig cfg;

#ifdef _WIN32
    (void)argc; (void)argv;
    const std::vector<std::string> args = GetUtf8Args();
#else
    const std::vector<std::string> args(argv, argv + argc);
#endif
    const int nargs = static_cast<int>(args.size());

    for (int i = 1; i < nargs; ++i) {
        const std::string& a = args[static_cast<size_t>(i)];
        const auto next = [&](int& idx) -> const char* {
            return (idx + 1 < nargs) ? args[static_cast<size_t>(++idx)].c_str() : nullptr;
        };

        if (a == "--help" || a == "-h") {
            PrintUsage();
            return 0;
        } else if (a == "--seed") {
            if (const char* v = next(i)) cfg.seed = static_cast<unsigned>(std::strtoul(v, nullptr, 10));
        } else if (a == "--width") {
            if (const char* v = next(i)) cfg.width = std::atoi(v);
        } else if (a == "--height") {
            if (const char* v = next(i)) cfg.height = std::atoi(v);
        } else if (a == "--shaders") {
            if (const char* v = next(i)) cfg.shaderDir = v;
        } else if (a == "--autospin") {
            cfg.autoOrbit = true;
        } else if (a == "--wireframe") {
            cfg.wireframe = true;
        } else if (a == "--type") {
            if (const char* v = next(i)) cfg.terrainType = v;
        } else if (a == "--scale") {
            if (const char* v = next(i)) cfg.scaleTest = std::atoi(v) != 0;
        } else if (a == "--cam") {
            if (const char* v = next(i)) {
                float x = 0.0f, y = 0.0f, z = 0.0f;
                if (std::sscanf(v, "%f,%f,%f", &x, &y, &z) == 3) {
                    cfg.hasCamera = true;
                    cfg.camX = x; cfg.camY = y; cfg.camZ = z;
                } else {
                    std::cerr << "--cam 格式应是 X,Y,Z, 例如 --cam 0,300,-1600\n";
                    return 2;
                }
            }
        } else if (a == "--yaw") {
            if (const char* v = next(i)) { cfg.hasCamera = true; cfg.yawDeg = static_cast<float>(std::atof(v)); }
        } else if (a == "--pitch") {
            if (const char* v = next(i)) { cfg.hasCamera = true; cfg.pitchDeg = static_cast<float>(std::atof(v)); }
        } else if (a == "--screenshot") {
            if (const char* v = next(i)) cfg.screenshotPath = v;
        } else {
            std::cerr << "未知参数: " << a << "\n";
            PrintUsage();
            return 2;
        }
    }

    // 默认可执行文件所在目录, 因为着色器 .spv 就在 exe 旁边。
    if (cfg.shaderDir.empty()) {
        std::error_code ec;
        const auto exeDir = std::filesystem::absolute(argv[0], ec).parent_path();
        cfg.shaderDir = ec ? std::string(".") : exeDir.string();
    }

    if (cfg.width < 320 || cfg.height < 240) {
        std::cerr << "窗口尺寸太小: " << cfg.width << "x" << cfg.height << "\n";
        return 2;
    }

    return vte::vk::RunTerrainWindow(cfg);
}
