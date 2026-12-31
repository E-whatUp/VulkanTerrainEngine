// ============================================================================
//  高度图导出: PNG (16位灰度 / 8位彩色预览) + RAW (uint16) + 参数表
// ----------------------------------------------------------------------------
//  PNG 编码器是自己写的 (仅 Deflate 存储块, 不压缩), 不引入任何第三方库 ——
//  为了不让"导出高度图"这种小功能把依赖树搞大。文件比压缩版大一些,
//  但任何看图软件都能打开。
// ============================================================================
#pragma once

#include <vte/terrain/terrain_presets.h>

#include <cstdint>
#include <string>

namespace vte::terrain {

/// 写出 16 位灰度 PNG (高度图本体)。像素值 = (h - min) / (max - min) * 65535。
/// 真实米制高度需要配合参数表里的 min/max 还原 (见 WriteHeightmapInfo)。
[[nodiscard]] bool WriteHeightmapPng16(const Heightmap& map, const std::string& path);

/// 写出 uint16 小端 RAW 文件 (行优先, 行 = z, 列 = x), 与 PNG 同一套归一化。
[[nodiscard]] bool WriteHeightmapRaw16(const Heightmap& map, const std::string& path);

/// 写出彩色预览 PNG: 按高度做色带 + 光照阴影 (只用于肉眼观察, 不改变数据)。
[[nodiscard]] bool WriteHeightmapPreviewPng(const Heightmap& map, const std::string& path);

/// 写一个简单的 key,value 参数表 (CSV), 包含还原高度所需的 min/max 与所有参数。
[[nodiscard]] bool WriteHeightmapParamsCsv(const Heightmap& map,
                                           const PresetSpec& spec,
                                           const GenConfig& cfg,
                                           const GenResult& result,
                                           const std::string& path);

/// 写自检报告 (文本), 内容与终端打印一致。
[[nodiscard]] bool WriteHeightmapReport(const GenResult& result,
                                        const PresetSpec& spec,
                                        const GenConfig& cfg,
                                        const std::string& path);

}  // namespace vte::terrain
