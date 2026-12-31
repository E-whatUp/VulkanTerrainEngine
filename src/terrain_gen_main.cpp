// ============================================================================
//  terrain_gen —— 按预设 (草原/丘陵/山地) 生成受约束的地形高度图
// ----------------------------------------------------------------------------
//  用法:
//    terrain_gen --preset hills --seed 1337
//    terrain_gen --all --seed 42
//    terrain_gen --preset mountains --res 512 --size 4096 --out output/heightmaps
//
//  每个预设都会: 生成 -> 自检 -> (失败则调整参数重试, 最多 20 次) ->
//  导出 PNG / RAW / 预览图 / 参数表 / 自检报告。
// ============================================================================

#include <vte/terrain/heightmap_io.h>
#include <vte/terrain/terrain_presets.h>
#include <vte/util/console_utf8.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifndef VTE_PROJECT_DIR
#  define VTE_PROJECT_DIR "."
#endif

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <shellapi.h>
#endif

namespace {

// ---------------------------------------------------------------------------
// 取 UTF-8 参数
// ---------------------------------------------------------------------------
// 为什么不用 main 的 argv: Windows PowerShell 5.1 会把中文参数按系统 ANSI
// 代码页 (中文系统是 GBK) 传给 argv, 而程序内部字符串是 UTF-8 —— 直接比较
// "--preset 山地" 会得到乱码 "ɽ��" 并报"未知预设"。
// 直接读宽字符命令行再转 UTF-8 就没有这个问题 (PowerShell 5.1/7/cmd 都行)。
#ifdef _WIN32
std::vector<std::string> GetUtf8Args() {
    std::vector<std::string> out;
    int argc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wargv) return out;
    for (int i = 0; i < argc; ++i) {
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
        "用法: terrain_gen [选项]\n"
        "  (不带任何参数 -> 进入交互模式, 一步步问你选预设 / 填地形码)\n"
        "  --interactive      强制交互模式\n"
        "  --preset NAME      grassland / hills / mountains (或 草原/丘陵/山地)\n"
        "  --code CODE        地形码, 例如 G-1337 / H-42 / M-2026 (种子可写文字)\n"
        "  --all              依次生成全部三个预设\n"
        "  --seed N           随机种子 (默认 1337, 同种子结果可复现)\n"
        "  --res N            每边采样点数 (默认按预设: 512)\n"
        "  --size M           世界边长 (米, 默认按预设)\n"
        "  --out DIR          输出目录 (默认 <工程>/output/heightmaps)\n"
        "  --max-attempts N   自检失败最多重试次数 (默认 20)\n"
        "  --help             显示本帮助\n";
}

void PrintReport(const vte::terrain::GenResult& r, const vte::terrain::PresetSpec& spec,
                 const vte::terrain::GenConfig& cfg) {
    const auto& s = r.stats;
    std::printf("============================================================\n");
    std::printf(" 预设: %s (%s)  地形码 %s  seed=%u  分辨率 %dx%d  世界 %.0f m  格距 %.2f m\n",
                spec.label, spec.name, vte::terrain::MakeTerrainCode(cfg.kind, cfg.seed).c_str(),
                cfg.seed, r.map.width, r.map.height,
                r.map.cellSize * (r.map.width - 1), r.map.cellSize);
    std::printf("------------------------------------------------------------\n");
    for (const auto& a : r.attempts) {
        std::printf("  尝试 #%d: 基线波长=%.0fm 细节波长=%.0fm 细节占比=%.1f%% 平滑=%d -> %s\n",
                    a.index, a.baseWavelength, a.detailWavelength,
                    a.detailRatio * 100.0f, a.smoothPasses,
                    a.ok ? "PASS" : ("FAIL: " + a.reason).c_str());
    }
    std::printf("------------------------------------------------------------\n");
    std::printf("  高度 min=%.2f m  max=%.2f m  p5=%.2f  p50=%.2f  p95=%.2f\n",
                s.minHeight, s.maxHeight, s.p5, s.p50, s.p95);
    std::printf("  相对高差 = %.2f m   (要求 [%.0f, %.0f])\n",
                s.relief, spec.rangeMin, spec.rangeMax);
    std::printf("  坡度 均值=%.2f°  p95=%.2f°  最大=%.2f°   (要求均值 [%.0f, %.0f]°, 局部最大 <= %.0f°)\n",
                s.slopeMeanDeg, s.slopeP95Deg, s.slopeMaxDeg,
                spec.meanSlopeMin, spec.meanSlopeMax, spec.localSlopeMax);
    std::printf("  高频细节占比 = %.2f%%   (要求 <= 10%%)\n", s.detailRatio * 100.0f);
    std::printf("  尺度锚点: 1.7m 人形 -> 高差/1.7 = %.1fx ; 15m 树 -> 高差/15 = %.1fx\n",
                s.humanScale, s.treeScale);
    std::printf("  判定: %s\n", r.ok ? "PASS" : ("FAIL (" + r.failReason + ")").c_str());
    std::printf("============================================================\n\n");
}

std::string BaseName(vte::terrain::TerrainPresetKind kind, const vte::terrain::GenConfig& cfg,
                     const vte::terrain::Heightmap& map) {
    return std::string(vte::terrain::PresetName(kind)) + "_" +
           std::to_string(cfg.seed) + "_" + std::to_string(map.width);
}

/// 生成一个预设: 打印报告并导出全部文件。返回是否通过自检。
bool RunOne(vte::terrain::TerrainPresetKind kind, const vte::terrain::GenConfig& baseCfg,
            const std::string& outDir, std::string* summaryCsv) {
    using namespace vte::terrain;

    const PresetSpec& spec = PresetSpecOf(kind);
    GenConfig cfg = baseCfg;
    cfg.kind = kind;

    GenResult r = GenerateTerrainPreset(cfg, nullptr);
    PrintReport(r, spec, cfg);

    std::filesystem::create_directories(outDir);
    const std::string stem = outDir + "/" + BaseName(kind, cfg, r.map);
    const bool okPng   = WriteHeightmapPng16(r.map, stem + ".png");
    const bool okRaw   = WriteHeightmapRaw16(r.map, stem + ".raw");
    const bool okPrev  = WriteHeightmapPreviewPng(r.map, stem + "_preview.png");
    const bool okCsv   = WriteHeightmapParamsCsv(r.map, spec, cfg, r, stem + "_params.csv");
    const bool okRep   = WriteHeightmapReport(r, spec, cfg, stem + "_report.txt");
    std::printf("  输出:\n    %s\n    %s\n    %s\n    %s\n    %s\n\n",
                (stem + ".png").c_str(), (stem + ".raw").c_str(),
                (stem + "_preview.png").c_str(), (stem + "_params.csv").c_str(),
                (stem + "_report.txt").c_str());
    if (!(okPng && okRaw && okPrev && okCsv && okRep)) {
        std::fprintf(stderr, "  !! 输出文件写入失败\n");
    }

    if (summaryCsv) {
        const auto& s = r.stats;
        summaryCsv->append(spec.name);
        summaryCsv->append("," + std::to_string(cfg.seed) + ",");
        summaryCsv->append(std::to_string(r.map.width) + "x" + std::to_string(r.map.height) + ",");
        summaryCsv->append(std::to_string(s.minHeight) + "," + std::to_string(s.maxHeight) + ",");
        summaryCsv->append(std::to_string(s.relief) + "," + std::to_string(s.slopeMeanDeg) + ",");
        summaryCsv->append(std::to_string(s.slopeP95Deg) + "," + std::to_string(s.slopeMaxDeg) + ",");
        summaryCsv->append(std::to_string(s.detailRatio * 100.0f) + ",");
        summaryCsv->append(std::to_string(s.humanScale) + "," + std::to_string(s.treeScale) + ",");
        summaryCsv->append(std::to_string(r.attempts.size()) + "," + std::string(r.ok ? "PASS" : "FAIL") + "\n");
    }
    return r.ok && okPng && okRaw && okPrev && okCsv && okRep;
}

// ---------------------------------------------------------------------------
// 简易交互模式: 不带参数 (或双击快捷方式) 时进入, 一步步问选什么预设、填地形码
// ---------------------------------------------------------------------------
std::string TrimStr(std::string s) {
    auto sp = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && sp(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && sp(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

int RunInteractive(const vte::terrain::GenConfig& baseCfg, std::string& outDir) {
    using namespace vte::terrain;
    std::cout << "============================================================\n"
                 " VulkanTerrainEngine - 地形生成器 (交互模式)\n"
                 "============================================================\n"
                 " 1) 草原 grassland  (相对高差 <= 15 m, 坡度 < 8°)\n"
                 " 2) 丘陵 hills      (相对高差 50-200 m, 坡度 5-15°)\n"
                 " 3) 山地 mountains  (相对高差 > 200 m, 坡度 15-35°)\n"
                 " 4) 全部三个\n";
    auto ask = [](const char* prompt) -> std::string {
        std::cout << prompt << std::flush;
        std::string line;
        if (!std::getline(std::cin, line)) return "";
        return TrimStr(line);
    };

    const std::string choice = ask(" 选择 [1-4, 回车=2]: ");
    GenConfig cfg = baseCfg;
    bool all = false;
    if (choice.empty() || choice == "2")      cfg.kind = TerrainPresetKind::Hills;
    else if (choice == "1")                   cfg.kind = TerrainPresetKind::Grassland;
    else if (choice == "3")                   cfg.kind = TerrainPresetKind::Mountains;
    else if (choice == "4")                   all = true;
    else { std::cout << " 无效的选择, 退出\n"; return 2; }

    const std::string defCode = MakeTerrainCode(cfg.kind, cfg.seed);
    const std::string code = ask((" 地形码 (回车=" + defCode + "; 例 G-1337 / H-42 / M-2026 / H-小山坡): ").c_str());
    if (!code.empty()) {
        TerrainPresetKind k = cfg.kind;
        uint32_t s = cfg.seed;
        if (ParseTerrainCode(code, k, s)) {
            cfg.seed = s;
            if (!all) cfg.kind = k;
            else std::cout << "  (全部模式只采用种子; 预设仍是全部三个)\n";
        } else {
            std::cout << " 地形码无法识别, 用默认 " << defCode << "\n";
        }
    }

    const std::string res = ask(" 分辨率 [512]: ");
    if (!res.empty()) cfg.resolution = std::atoi(res.c_str());
    const std::string out = ask((" 输出目录 [" + outDir + "]: ").c_str());
    if (!out.empty()) outDir = out;
    std::cout << "\n";

    std::string summary = "preset,seed,resolution,heightMinM,heightMaxM,reliefM,"
                          "slopeMeanDeg,slopeP95Deg,slopeMaxDeg,detailPercent,"
                          "humanScale,treeScale,attempts,pass\n";
    bool ok = true;
    if (all) {
        for (TerrainPresetKind k : {TerrainPresetKind::Grassland, TerrainPresetKind::Hills,
                                    TerrainPresetKind::Mountains}) {
            ok = RunOne(k, cfg, outDir, &summary) && ok;
        }
    } else {
        ok = RunOne(cfg.kind, cfg, outDir, &summary);
    }
    {
        std::ofstream f(outDir + "/summary.csv");
        if (f) f << summary;
    }
    std::printf("汇总已写入: %s\\summary.csv\n", outDir.c_str());
    std::printf("\n完成 (%s). 按回车退出...", ok ? "PASS" : "FAIL");
    std::string dummy;
    std::getline(std::cin, dummy);
    return ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    vte::util::EnableUtf8Console();

    // 参数统一用 UTF-8 字符串: Windows 下从宽字符命令行转换, 避免 PowerShell 5.1
    // 把中文参数按 GBK 传进 argv 导致匹配失败。
#ifdef _WIN32
    (void)argc; (void)argv;
    const std::vector<std::string> args = GetUtf8Args();
#else
    const std::vector<std::string> args(argv, argv + argc);
#endif

    vte::terrain::GenConfig cfg;
    cfg.kind = vte::terrain::TerrainPresetKind::Hills;
    cfg.maxAttempts = 20;

    bool all = false;
    std::string outDir = std::string(VTE_PROJECT_DIR) + "/output/heightmaps";
    bool havePreset = false;
    bool interactive = false;

    const int nargs = static_cast<int>(args.size());
    if (nargs <= 1) interactive = true;   // 不带参数 = 双击启动 = 交互模式
    for (int i = 1; i < nargs; ++i) {
        const std::string& a = args[static_cast<size_t>(i)];
        const auto next = [&](int& idx) -> const char* {
            return (idx + 1 < nargs) ? args[static_cast<size_t>(++idx)].c_str() : nullptr;
        };
        if (a == "--help" || a == "-h") {
            PrintUsage();
            return 0;
        } else if (a == "--preset") {
            if (const char* v = next(i)) {
                if (!vte::terrain::ParsePresetName(v, cfg.kind)) {
                    std::fprintf(stderr, "未知预设: %s (可用: grassland/hills/mountains 或 草原/丘陵/山地)\n", v);
                    return 2;
                }
                havePreset = true;
            }
        } else if (a == "--interactive" || a == "-i") {
            interactive = true;
        } else if (a == "--code") {
            if (const char* v = next(i)) {
                if (vte::terrain::ParseTerrainCode(v, cfg.kind, cfg.seed)) {
                    havePreset = true;
                } else {
                    std::fprintf(stderr, "无法识别地形码: %s (例: G-1337 / H-42 / M-2026)\n", v);
                    return 2;
                }
            }
        } else if (a == "--all") {
            all = true;
        } else if (a == "--seed") {
            if (const char* v = next(i)) cfg.seed = static_cast<unsigned>(std::strtoul(v, nullptr, 10));
        } else if (a == "--res") {
            if (const char* v = next(i)) cfg.resolution = std::atoi(v);
        } else if (a == "--size") {
            if (const char* v = next(i)) cfg.worldSize = static_cast<float>(std::atof(v));
        } else if (a == "--out") {
            if (const char* v = next(i)) outDir = v;
        } else if (a == "--max-attempts") {
            if (const char* v = next(i)) cfg.maxAttempts = std::atoi(v);
        } else {
            std::fprintf(stderr, "未知参数: %s\n", a.c_str());
            PrintUsage();
            return 2;
        }
    }

    if (interactive) {
        return RunInteractive(cfg, outDir);
    }

    if (cfg.resolution != 0 && cfg.resolution < 64) {
        std::fprintf(stderr, "--res 至少 64\n");
        return 2;
    }
    if (cfg.maxAttempts < 1) cfg.maxAttempts = 1;

    std::string summary = "preset,seed,resolution,heightMinM,heightMaxM,reliefM,"
                          "slopeMeanDeg,slopeP95Deg,slopeMaxDeg,detailPercent,"
                          "humanScale,treeScale,attempts,pass\n";

    bool ok = true;
    if (all) {
        for (vte::terrain::TerrainPresetKind k : {vte::terrain::TerrainPresetKind::Grassland,
                                                  vte::terrain::TerrainPresetKind::Hills,
                                                  vte::terrain::TerrainPresetKind::Mountains}) {
            ok = RunOne(k, cfg, outDir, &summary) && ok;
        }
    } else if (havePreset) {
        ok = RunOne(cfg.kind, cfg, outDir, &summary);
    } else {
        PrintUsage();
        return 2;
    }

    // 汇总表 (CSV, 每次运行都会覆盖)
    {
        std::ofstream f(outDir + "/summary.csv");
        if (f) f << summary;
    }
    std::printf("汇总已写入: %s\\summary.csv\n", outDir.c_str());
    return ok ? 0 : 1;
}
