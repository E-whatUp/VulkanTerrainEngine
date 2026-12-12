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

namespace {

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

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        const auto next = [&](int& idx) -> const char* {
            return (idx + 1 < argc) ? argv[++idx] : nullptr;
        };

        if (std::strcmp(a, "--help") == 0 || std::strcmp(a, "-h") == 0) {
            PrintUsage();
            return 0;
        } else if (std::strcmp(a, "--seed") == 0) {
            if (const char* v = next(i)) cfg.seed = static_cast<unsigned>(std::strtoul(v, nullptr, 10));
        } else if (std::strcmp(a, "--width") == 0) {
            if (const char* v = next(i)) cfg.width = std::atoi(v);
        } else if (std::strcmp(a, "--height") == 0) {
            if (const char* v = next(i)) cfg.height = std::atoi(v);
        } else if (std::strcmp(a, "--shaders") == 0) {
            if (const char* v = next(i)) cfg.shaderDir = v;
        } else if (std::strcmp(a, "--autospin") == 0) {
            cfg.autoOrbit = true;
        } else if (std::strcmp(a, "--wireframe") == 0) {
            cfg.wireframe = true;
        } else if (std::strcmp(a, "--cam") == 0) {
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
        } else if (std::strcmp(a, "--yaw") == 0) {
            if (const char* v = next(i)) { cfg.hasCamera = true; cfg.yawDeg = static_cast<float>(std::atof(v)); }
        } else if (std::strcmp(a, "--pitch") == 0) {
            if (const char* v = next(i)) { cfg.hasCamera = true; cfg.pitchDeg = static_cast<float>(std::atof(v)); }
        } else if (std::strcmp(a, "--screenshot") == 0) {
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
