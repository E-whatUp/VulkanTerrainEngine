// ============================================================================
//  控制台 UTF-8 输出
// ----------------------------------------------------------------------------
//  为什么需要这个:
//    本工程用 /utf-8 编译, 所以源码里的中文字符串在可执行文件里是 **UTF-8 字节**。
//    但 Windows 控制台默认代码页是 936 (GBK), 会把 UTF-8 字节按本地代码页解释
//    —— 于是 "环境验证" 显示成 "鐜楠岃瘉"。
//
//    用 `Get-Content -Encoding UTF8` 之类的工具重定向输出时看着正常, 那只是因为
//    读取方按 UTF-8 解码了; 直接看控制台窗口就是乱码。所以必须在程序里显式把
//    控制台的输出代码页设成 UTF-8。
//
//  用法: 在 main() 开头调用一次 vte::util::EnableUtf8Console();
//
//  实现说明: 刻意 **不包含 <windows.h>**。
//    只需要两个函数, 但 windows.h 会引入一大堆宏 (min/max/APIENTRY ...),
//    与 GLFW / Vulkan 的头文件相互干扰 —— 实测会报 "APIENTRY 宏重定义"。
//    所以这里直接声明这两个 kernel32 导出函数, 干净且零依赖。
// ============================================================================
#pragma once

#ifdef _WIN32

// kernel32.dll 导出, __stdcall 调用约定 (x64 上被忽略, x86 上必须写对)。
extern "C" __declspec(dllimport) int __stdcall SetConsoleOutputCP(unsigned int codePage);
extern "C" __declspec(dllimport) int __stdcall SetConsoleCP(unsigned int codePage);

#endif

namespace vte::util {

/// UTF-8 的代码页编号。
inline constexpr unsigned int kCodePageUtf8 = 65001u;

/// 把控制台输入/输出代码页切成 UTF-8, 使中文正常显示。
/// 非 Windows 平台上是空操作 (Linux/macOS 终端本来就是 UTF-8)。
/// 输出被重定向到文件时没有真正的控制台, 这两个调用会失败 —— 无所谓, 忽略返回值。
inline void EnableUtf8Console() noexcept {
#ifdef _WIN32
    ::SetConsoleOutputCP(kCodePageUtf8);
    ::SetConsoleCP(kCodePageUtf8);
#endif
}

}  // namespace vte::util
