# ============================================================================
#  VulkanTerrainEngine - CMake 构建脚本
# ----------------------------------------------------------------------------
#  特点:
#    * 全部使用相对路径 (CMAKE_CURRENT_SOURCE_DIR), 整个项目可随意移动/备份,
#      不再依赖桌面上的中文路径。
#    * 依赖已放在 third_party/ 下, 因此这个工程是自包含的。
#
#  用法 (在项目根目录):
#    cmake -S . -B build -G "Visual Studio 18 2026" -A x64
#    cmake --build build --config Debug
#    然后运行 build\Debug\VulkanTerrainEngine.exe
# ============================================================================

cmake_minimum_required(VERSION 3.20)

project(VulkanTerrain LANGUAGES CXX)

# ---------------------------------------------------------------------------
# C++ 标准
# ---------------------------------------------------------------------------
# 本机实测 (MSVC 19.51.36256):
#   /std:c++20     -> _MSVC_LANG=202002L  可用
#   /std:c++23     -> 不被识别, 仅警告 D9002 后静默退回 C++14! 不要用
#   /std:c++latest -> _MSVC_LANG=202400L  可用 (开 C++23)
# 因此选 C++20: 稳定、可用, 且避免 C++23 的编译器支持差异。
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
# 注意: 不要再设 CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG/_RELEASE 为同一目录。
# 那会让 MSBuild 增量检查把 Release 的链接判成"已是最新"而跳过,
# 结果 Debug 的 exe 被当作 Release 运行 (症状: Release 下还是慢、Debug 警告还在)。

# ---------------------------------------------------------------------------
# 源码编码: 强制 UTF-8
# ---------------------------------------------------------------------------
# 【必须保留, 否则中文注释会导致编译失败】
# 本机代码页是 936 (GBK)。MSVC 在非 UTF-8 代码页下读 UTF-8 源文件时:
#   1. 报 warning C4819 (文件包含不能在当前代码页中表示的字符)
#   2. 更严重的是会**错误切分 token**, 把中文注释后面的代码解析坏,
#      典型症状是莫名其妙的 "语法错误: public" / "缺少类型说明符" ——
#      看起来像 C++ 语法问题, 实际是编码问题。
#
# 两种修法:
#   (a) 每个源文件存成 UTF-8 with BOM —— 有效但脆弱, 编辑器一不小心就把 BOM 去掉
#   (b) /utf-8 编译选项 —— 显式告诉编译器源码是 UTF-8, 与 BOM 无关 (本工程采用)
# 这里选 (b), 因为它不依赖"每个文件都被正确保存过"这个前提。
if(MSVC)
    add_compile_options(/utf-8)

    # MSVC 把 C 标准库的 fopen/strcpy 等标记为"不安全", 报 warning C4996。
    # 这些函数在标准里完全合法, 而且用 fopen_s 会让代码绑死 Windows。
    # 本项目要保持跨平台 (以后可能上 Linux/Mac), 所以屏蔽这条警告。
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

# ---------------------------------------------------------------------------
# 依赖路径 (相对项目根)
# ---------------------------------------------------------------------------
# 注意: GLFW 官方 "bin" 包只含预编译库, 不含源码/src, 所以不能 add_subdirectory,
#       只能直接链接预编译的 glfw3.lib。
#       lib-vc2022 是 GLFW 3.4 官方为 VS2015~2022 提供的 ABI, VS2026 (v145) 可直接用。
set(GLFW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/glfw")
set(GLM_ROOT  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/glm")
# 注意: third_party/glm/glm.hpp 说明 glm 的"包含根"是 third_party 而不是 third_party/glm。
# 只有把父目录加进 include path, #include <glm/glm.hpp> 才能解析到 third_party/glm/glm.hpp。
set(GLM_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party")

foreach(_p "${GLFW_ROOT}/include/GLFW/glfw3.h"
           "${GLFW_ROOT}/lib-vc2022/glfw3.lib"
           "${GLFW_ROOT}/lib-vc2022/glfw3_mt.lib"
           "${GLM_ROOT}/glm.hpp")
    if(NOT EXISTS "${_p}")
        message(FATAL_ERROR "缺少依赖文件: ${_p}\n请确认 third_party/ 目录完整。")
    endif()
endforeach()

# GLFW 预编译库和运行时的对应关系 (用 dumpbin /directives 实测出来的):
#   glfw3.lib      -> /DEFAULTLIB:MSVCRT   对应 Release 运行时 (/MD)
#   glfw3_mt.lib   -> /DEFAULTLIB:LIBCMT   对应静态运行时 (/MT)
#   glfw3dll.lib   -> 无 CRT 记录, 是 glfw3.dll 的导入库
#
# Debug 配置用的是 /MDd (MSVCRTD)。如果这时链接 glfw3.lib, 链接器会同时看到
# MSVCRTD(来自工程) 和 MSVCRT(来自 glfw3.lib), 于是报:
#     LNK4098: 默认库"MSVCRT"与其他库的使用冲突
# 所以这里按配置挑库: 自编译的 Debug 也统一用 /MD 运行时, 与 glfw3.lib 对齐。
set(GLFW_LIB "${GLFW_ROOT}/lib-vc2022/glfw3.lib")

# ---------------------------------------------------------------------------
# Vulkan SDK
# ---------------------------------------------------------------------------
# 【重要坑, 实测踩到过】
# CMake 4.4 的 FindVulkan 把 SDK 头目录以 `/external:I` 的形式注入, 而 MSVC 要求
# /external:I 必须配 /external:W<级别>, 否则报:
#     warning D9007: "/external:I" 需要 "/external:W"; 选项被忽略
#     fatal error C1083: 无法打开包括文件: "vulkan/vulkan.h"
# 也就是说这个工程用 find_package(Vulkan) 的 Vulkan::Vulkan 会编译失败。
# 因此这里改为: 用 ENV{VULKAN_SDK} 自己拼路径, 通过普通 /I 注入。
if(NOT DEFINED ENV{VULKAN_SDK} OR "$ENV{VULKAN_SDK}" STREQUAL "")
    message(FATAL_ERROR "环境变量 VULKAN_SDK 未设置。请确认 Vulkan SDK 已安装并已刷新环境变量。")
endif()

file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" VULKAN_SDK_DIR)
set(VULKAN_INCLUDE_DIR "${VULKAN_SDK_DIR}/Include")
set(VULKAN_LIBRARY     "${VULKAN_SDK_DIR}/Lib/vulkan-1.lib")

if(NOT EXISTS "${VULKAN_INCLUDE_DIR}/vulkan/vulkan.h")
    message(FATAL_ERROR "找不到 ${VULKAN_INCLUDE_DIR}/vulkan/vulkan.h")
endif()
if(NOT EXISTS "${VULKAN_LIBRARY}")
    message(FATAL_ERROR "找不到 ${VULKAN_LIBRARY}")
endif()

message(STATUS "Vulkan SDK:    ${VULKAN_SDK_DIR}")
message(STATUS "Vulkan 头文件: ${VULKAN_INCLUDE_DIR}")
message(STATUS "Vulkan 库:     ${VULKAN_LIBRARY}")


# ===========================================================================
#  库划分
# ---------------------------------------------------------------------------
#  vte_util     头文件库: 控制台编码等小工具
#  vte_terrain  地形算法 (纯 CPU, 不依赖 Vulkan / GLFW)
#  vte_render   软件光栅器 (依赖 vte_terrain)
#  vte_vk        Vulkan 实时渲染器 (依赖 vte_terrain + Vulkan + GLFW + GLM)
#
#  公共头文件放在 include/, 统一用 #include <vte/xxx/yyy.h> 引入。
#  这样库的公开边界很清楚: 谁 include 了 <vte/vk/...> 就一定依赖图形栈,
#  只 include <vte/terrain/...> 则永远可以脱离图形环境编译 (便于以后做
#  node-addon-api 绑定或换渲染后端)。
# ===========================================================================
set(VTE_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/include")

# 所有目标共用的编译设置
function(vte_common_setup target_name)
    set_property(TARGET ${target_name} PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /permissive-)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# vte_util —— 纯头文件库
# ---------------------------------------------------------------------------
add_library(vte_util INTERFACE)
target_include_directories(vte_util INTERFACE "${VTE_INCLUDE_ROOT}")

# ---------------------------------------------------------------------------
# vte_terrain —— 地形算法
# ---------------------------------------------------------------------------
# 刻意只依赖 C++ 标准库。原因:
#   1) 算法能独立编译测试, 不被图形环境卡住;
#   2) 以后用 node-addon-api 绑定时, 需要不拖 Vulkan 的模块;
#   3) 可复用给其它渲染后端。
add_library(vte_terrain STATIC
    src/terrain/noise.cpp
    src/terrain/height_field.cpp
    src/terrain/quadtree_lod.cpp
    src/terrain/quad_mesh.cpp
    src/terrain/terrain_presets.cpp
    src/terrain/heightmap_io.cpp
)
target_include_directories(vte_terrain PUBLIC "${VTE_INCLUDE_ROOT}")
target_link_libraries(vte_terrain PUBLIC vte_util)
vte_common_setup(vte_terrain)

# ---------------------------------------------------------------------------
# vte_render —— 软件光栅器 (出图/验证用, 不碰 Vulkan)
# ---------------------------------------------------------------------------
add_library(vte_render STATIC
    src/render/image.cpp
    src/render/software_renderer.cpp
)
target_include_directories(vte_render PUBLIC "${VTE_INCLUDE_ROOT}")
target_link_libraries(vte_render PUBLIC vte_terrain)
vte_common_setup(vte_render)

# ---------------------------------------------------------------------------
# vte_vk —— Vulkan 实时渲染器
# ---------------------------------------------------------------------------
add_library(vte_vk STATIC
    src/vk/vulkan_renderer.cpp
    src/vk/camera_controller.cpp
)
target_include_directories(vte_vk
    PUBLIC  "${VTE_INCLUDE_ROOT}"
    PRIVATE "${GLFW_ROOT}/include"
            "${GLM_INCLUDE_ROOT}"
            "${VULKAN_INCLUDE_DIR}"      # 普通 /I, 不能用 /external:I
)
target_link_libraries(vte_vk
    PUBLIC  vte_terrain vte_util
    PRIVATE "${VULKAN_LIBRARY}" "${GLFW_LIB}"
)
if(WIN32)
    # imm32: 相机控制器用 ImmAssociateContext 断开输入法
    target_link_libraries(vte_vk PRIVATE opengl32 gdi32 user32 shell32 imm32)
endif()
vte_common_setup(vte_vk)

# ===========================================================================
#  着色器编译 (GLSL -> SPIR-V)
# ===========================================================================
set(GLSLC_EXE "${VULKAN_SDK_DIR}/Bin/glslc.exe")
set(SHADER_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(SHADER_OUT_DIR "${CMAKE_BINARY_DIR}/shaders")

if(NOT EXISTS "${GLSLC_EXE}")
    message(FATAL_ERROR "找不到 glslc: ${GLSLC_EXE}")
endif()

set(SHADER_SPIRV
    "${SHADER_OUT_DIR}/terrain.vert.spv"
    "${SHADER_OUT_DIR}/terrain.frag.spv"
)
add_custom_command(
    OUTPUT ${SHADER_SPIRV}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT_DIR}"
    COMMAND "${GLSLC_EXE}" -o "${SHADER_OUT_DIR}/terrain.vert.spv" "${SHADER_SRC_DIR}/terrain.vert"
    COMMAND "${GLSLC_EXE}" -o "${SHADER_OUT_DIR}/terrain.frag.spv" "${SHADER_SRC_DIR}/terrain.frag"
    DEPENDS "${SHADER_SRC_DIR}/terrain.vert" "${SHADER_SRC_DIR}/terrain.frag"
    COMMENT "编译 GLSL 着色器 -> SPIR-V"
)
add_custom_target(vte_shaders ALL DEPENDS ${SHADER_SPIRV})

# ===========================================================================
#  可执行文件
# ===========================================================================
set(VTE_BIN_DIR "${CMAKE_BINARY_DIR}/bin")

# --- terrain_test: 算法测试 + 软件渲染出图 ---
add_executable(terrain_test src/terrain_test.cpp)
target_link_libraries(terrain_test PRIVATE vte_render)
set_target_properties(terrain_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${VTE_BIN_DIR}")
vte_common_setup(terrain_test)
# 图片统一写到 <工程根>/output, 不受当前工作目录影响。
target_compile_definitions(terrain_test PRIVATE VTE_PROJECT_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# --- env_check: 环境验证 (main.cpp) ---
#
# 【为什么项目名叫 env_check, 不叫 VulkanTerrain】
#   原来它叫 VulkanTerrain, 和实时窗口的 vulkan_terrain 只差一个下划线:
#     * VS 会记住上次的"启动项目", 按 F5 常常启动到它 (只会弹一个空窗口);
#     * 它一旦在跑, 再编译就是 LNK1104 无法打开 exe (文件被运行中的进程锁住)。
#   改成一个名字就没有这些歧义了。
add_executable(env_check main.cpp)
target_include_directories(env_check PRIVATE
    "${GLFW_ROOT}/include"
    "${GLM_INCLUDE_ROOT}"
    "${VULKAN_INCLUDE_DIR}")
target_link_libraries(env_check PRIVATE
    vte_util
    "${VULKAN_LIBRARY}"
    "${GLFW_LIB}")
if(WIN32)
    target_link_libraries(env_check PRIVATE opengl32 gdi32 user32 shell32)
endif()
vte_common_setup(env_check)
add_dependencies(env_check vte_shaders   # 保持输出目录里有 .spv, 便于排查
                 )
add_custom_command(TARGET env_check POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${GLFW_ROOT}/lib-vc2022/glfw3.dll" "$<TARGET_FILE_DIR:env_check>"
    COMMENT "复制 glfw3.dll")

# --- vulkan_terrain: 实时地形窗口 ---
add_executable(vulkan_terrain src/vulkan_main.cpp)
target_link_libraries(vulkan_terrain PRIVATE vte_vk)
if(WIN32)
    target_link_libraries(vulkan_terrain PRIVATE shell32)   # CommandLineToArgvW (中文参数)
endif()
set_target_properties(vulkan_terrain PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${VTE_BIN_DIR}")
vte_common_setup(vulkan_terrain)
add_dependencies(vulkan_terrain vte_shaders)
add_custom_command(TARGET vulkan_terrain POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${GLFW_ROOT}/lib-vc2022/glfw3.dll" "$<TARGET_FILE_DIR:vulkan_terrain>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${SHADER_OUT_DIR}/terrain.vert.spv" "$<TARGET_FILE_DIR:vulkan_terrain>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${SHADER_OUT_DIR}/terrain.frag.spv" "$<TARGET_FILE_DIR:vulkan_terrain>"
    COMMENT "复制 glfw3.dll 与着色器到输出目录")

# --- terrain_gen: 按预设生成受约束的高度图 (草原/丘陵/山地) ---
add_executable(terrain_gen src/terrain_gen_main.cpp)
target_link_libraries(terrain_gen PRIVATE vte_terrain)
if(WIN32)
    # CommandLineToArgvW (读宽字符命令行, 解决 PowerShell 5.1 中文参数 GBK 乱码)
    target_link_libraries(terrain_gen PRIVATE shell32)
endif()
set_target_properties(terrain_gen PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${VTE_BIN_DIR}")
vte_common_setup(terrain_gen)
target_compile_definitions(terrain_gen PRIVATE VTE_PROJECT_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# ---------------------------------------------------------------------------
# VS 打开 CMake 生成的解决方案时, 默认启动项目设成实时地形窗口。
# (不设的话按 F5 会去"运行" ALL_BUILD, 那个伪项目不是可执行文件, 会报拒绝访问)
# ---------------------------------------------------------------------------
set_property(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" PROPERTY VS_STARTUP_PROJECT vulkan_terrain)
