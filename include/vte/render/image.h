// ============================================================================
//  极简图像缓冲 + PPM 写出
// ----------------------------------------------------------------------------
//  为什么用 PPM: 它是唯一一个"完全不需要任何库"的通用图片格式 —— 头部是
//  纯 ASCII 文本, 像素是原始 RGB。写起来 20 行, 而且 GIMP / IrfanView /
//  ImageMagick / Python-Pillow 都能直接打开 (Photoshop 需要装插件)。
//  对一个"验证地形长什么样"的调试工具来说足够了。
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vte::image {

struct Color {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

/// 带深度缓冲的 RGB 图像。
class Framebuffer {
public:
    Framebuffer(int width, int height);

    [[nodiscard]] int Width()  const noexcept { return width_; }
    [[nodiscard]] int Height() const noexcept { return height_; }

    /// 清空并用指定颜色填充。
    void Clear(Color color);

    /// 清空颜色并按"无穷远"清空深度。
    void Clear(Color color, float depth);

    void SetPixel(int x, int y, Color c) noexcept {
        const size_t i = static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x);
        pixels_[i] = c;
    }

    [[nodiscard]] Color GetPixel(int x, int y) const noexcept {
        const size_t i = static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x);
        return pixels_[i];
    }

    [[nodiscard]] float GetDepth(int x, int y) const noexcept {
        const size_t i = static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x);
        return depth_[i];
    }

    void SetDepth(int x, int y, float d) noexcept {
        const size_t i = static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x);
        depth_[i] = d;
    }

    /// 写出为 PPM (P6, 二进制)。
    [[nodiscard]] bool WritePpm(const std::string& path) const;

    /// 写出为 PPM, 并按 scale 倍整数放大 (最近邻)。
    /// 便于把 800x600 的调试图放大成能看清细节的尺寸。
    [[nodiscard]] bool WritePpmScaled(const std::string& path, int scale) const;

private:
    int width_  = 0;
    int height_ = 0;
    std::vector<Color> pixels_;
    std::vector<float> depth_;
};

}  // namespace vte::image
