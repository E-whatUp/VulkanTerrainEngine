#include <vte/render/image.h>

#include <cstdio>

namespace vte::image {

Framebuffer::Framebuffer(int width, int height)
    : width_(width), height_(height),
      pixels_(static_cast<size_t>(width) * static_cast<size_t>(height)),
      depth_(static_cast<size_t>(width) * static_cast<size_t>(height), 1.0f) {}

void Framebuffer::Clear(Color color) {
    for (auto& p : pixels_) p = color;
}

void Framebuffer::Clear(Color color, float depth) {
    Clear(color);
    for (auto& d : depth_) d = depth;
}

bool Framebuffer::WritePpm(const std::string& path) const {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) return false;

    // P6 头部: 魔数, 宽, 高, 最大值 —— 之间用空白分隔。
    // 注意必须先写 "\n" 再写二进制数据, 否则第一个像素字节可能被当成头部的一部分。
    std::fprintf(f, "P6\n%d %d\n255\n", width_, height_);

    // 逐行写出, 避免为整张图再开一份连续缓冲。
    std::vector<uint8_t> row(static_cast<size_t>(width_) * 3);
    for (int y = 0; y < height_; ++y) {
        for (int x = 0; x < width_; ++x) {
            const Color c = pixels_[static_cast<size_t>(y) * static_cast<size_t>(width_) +
                                    static_cast<size_t>(x)];
            row[static_cast<size_t>(x) * 3 + 0] = c.r;
            row[static_cast<size_t>(x) * 3 + 1] = c.g;
            row[static_cast<size_t>(x) * 3 + 2] = c.b;
        }
        if (std::fwrite(row.data(), 1, row.size(), f) != row.size()) {
            std::fclose(f);
            return false;
        }
    }

    std::fclose(f);
    return true;
}

bool Framebuffer::WritePpmScaled(const std::string& path, int scale) const {
    if (scale <= 1) return WritePpm(path);

    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) return false;

    const int outW = width_ * scale;
    const int outH = height_ * scale;
    std::fprintf(f, "P6\n%d %d\n255\n", outW, outH);

    std::vector<uint8_t> row(static_cast<size_t>(outW) * 3);
    for (int y = 0; y < height_; ++y) {
        for (int x = 0; x < width_; ++x) {
            const Color c = pixels_[static_cast<size_t>(y) * static_cast<size_t>(width_) +
                                    static_cast<size_t>(x)];
            for (int s = 0; s < scale; ++s) {
                const size_t off = (static_cast<size_t>(x) * static_cast<size_t>(scale) +
                                    static_cast<size_t>(s)) * 3;
                row[off + 0] = c.r;
                row[off + 1] = c.g;
                row[off + 2] = c.b;
            }
        }
        // 同一行重复写 scale 次 (垂直放大)
        for (int s = 0; s < scale; ++s) {
            if (std::fwrite(row.data(), 1, row.size(), f) != row.size()) {
                std::fclose(f);
                return false;
            }
        }
    }

    std::fclose(f);
    return true;
}

}  // namespace vte::image
