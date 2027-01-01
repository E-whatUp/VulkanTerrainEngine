# VulkanTerrainEngine

基于 Vulkan 的连续地形实时生成与渲染系统。
目标：轻量级、开源、四边形优先（quad-first）的程序化地形生成库，可导出 OBJ/FBX，并可嵌入游戏引擎。

技术栈：C++20 / Vulkan / GLFW / GLM，构建系统 CMake。

---

## 快速开始

前置条件：Vulkan SDK、Visual Studio 2026（含 C++ 桌面开发工作负载）、CMake。

```powershell
cd <项目根>
cmake --preset x64
cmake --build --preset release          # 交互请用 Release

# 实时地形窗口
.\build\bin\Release\vulkan_terrain.exe

# 算法测试 + 出图 (图片写到 output/)
.\build\bin\Release\terrain_test.exe

# 环境自检
.\build\bin\Release\VulkanTerrain.exe
```

> **必须用 Release。** 地形网格生成在 Debug 下慢 20~30 倍（实测 4.9 秒 vs 0.6 秒），
> 漫游会明显跟不上。程序启动时如果检测到 Debug 会主动打印警告。

### 窗口内操作

| 操作 | 作用 |
|---|---|
| **左键单击** | 捕获鼠标, 进入自由视角 (光标隐藏并锁定在窗口内) |
| 移动鼠标 | 转视角 |
| `W/A/S/D` | 前后左右移动 |
| `Shift` | 加速 (×4) |
| `F` | 切换 **飞行 / 走路** |
| `Space` | 跳跃 (仅走路模式, 站在地形上才生效) |
| `E` / `Q` | 飞行模式下升降 |
| `H` | 显示/隐藏 HUD (窗口标题上的状态行) |
| `G` | 切换 **线框 / 实体** (查区块接缝、裂缝用) |
| 右键 / `Esc` | 释放鼠标捕获 |
| `Esc` (未捕获时) | 退出 |

走路模式会按真实地形高度落地、受重力、能跳 —— 地面高度直接取自 `HeightField::Height()`。

### Debug 构建专用（Release 没有这些）

| 功能 | 用法 |
|---|---|
| 地形类型 | `--type grassland\|hills\|mountains`（或 草原/丘陵/山地）；窗口里按 **`T`** 循环切换 |
| 尺度实验 | 默认开：**地形高度 ×10、人物视高 ×0.1**（1.8 m → 0.18 m，近裁面 0.05 m）；`--scale 0` 关闭 |

Debug 默认启动就是**丘陵 + 尺度实验**；`--type noise` 回到旧的噪声地形。
三种类型都用 `terrain_gen` 同一套生成器（512×512 覆盖窗口的 8192 m 世界，自检 PASS 才用），
标题栏 HUD 会显示当前地形（如 `地形 山地 x10/人x0.1`）。

### 输入法 (IME) 干扰

Windows 下只要窗口是活动窗口, 中文输入法就会挂上 IME 上下文, 于是按 `W/A/S/D`
会被当成拼音输入吞掉, 还弹候选框。

处理: 创建窗口后调用 `ImmAssociateContext(hwnd, nullptr)` 显式断开该窗口的输入法
上下文 (见 `src/vk/camera_controller.cpp`), 捕获鼠标时再断一次。以后若要加聊天框,
需要在对输入框聚焦时把原来的 `HIMC` 恢复回去。

### 从旧项目「寻光0.0.1」借鉴了什么

那是个 DirectXTK 的 C++ Win32 程序, 可复用的部分:

| 旧项目 | 位置 | 状态 |
|---|---|---|
| 前向 / 右向量 / WASD 合成 | `FileName.cpp:1005-1015` | 已移植 |
| 重力 + 跳跃 + 落地钳制 | `FileName.cpp:1057-1066` | 已移植, 地面改成真实地形高度 |
| 鼠标捕获 (隐藏光标 + 取增量) | `FileName.cpp:619-655` | 已移植, 改用 GLFW `CURSOR_DISABLED` + 原始鼠标 |
| HUD 字段 (FPS/坐标/朝向/鼠标状态) | `DebugHUD.cpp:88-103` | 已移植到窗口标题 (SpriteFont 不能直接用) |
| 禁止输入法 | **没有** | 新写 |

顺手修掉的两个问题:

1. **水平转向是反的** —— 旧代码和上一版都是 `yaw += dx`。相机朝 `+Z` 时 `+X` 在
   **左边** (`right = forward × up = -X`), 所以鼠标右移应该是 `yaw -= dx`。
2. **退出码 `0xC0000409`** —— 后台网格线程在 `Shutdown()` 里漏了 `join()`,
   `std::thread` 析构时 `joinable() == true`, 标准规定调用 `std::terminate()`。
   崩溃点看起来"在析构函数之后", 很难定位, 靠给退出流程打点才找到。

也支持离屏渲染（不需要人看窗口，用于自动化验证）：

```powershell
.\build\bin\Release\vulkan_terrain.exe --screenshot output\vk.ppm
.\build\bin\Release\vulkan_terrain.exe --autospin        # 自动漫游 + 每秒打印 FPS
.\build\bin\Release\vulkan_terrain.exe --wireframe       # 线框模式 (里面按 G 也能切)
```

也可以直接开 VS 图形界面：

```powershell
cmake --preset x64
start build\vulkan_terrain.slnx
```

> 输出目录按配置分开（`bin\Debug` / `bin\Release`）。这是**必须**的：曾经两者
> 指向同一个 `bin\`，MSBuild 的增量检查会把 Release 的链接判成"已是最新"而跳过，
> 结果 Debug 的 exe 被当成 Release 运行。

## 性能：相机一动就卡的由来

三个独立原因，按发现顺序：

1. **`AppendToBatch` 里的 O(n²) 拷贝**（真正的元凶）
   ```cpp
   batch.triangles.reserve(batch.triangles.size() + mesh.triangles.size());  // ❌
   ```
   每次 reserve 到**精确大小**会破坏 vector 的几何扩容，6828 个块每块都重新分配
   并复制整个数组，累计拷贝约 6 GB → 网格生成 14.4 秒。
   改成"容量不足时翻倍"后降到 0.61 秒（**24 倍**）。

   > 定位方法：先分阶段计时（选择 / 邻居 / 网格 / 上传），发现只有网格生成异常；
   > 再单独微基准 `Height()`（359ns，1.53M 次才 0.55 秒），立刻排除了噪声计算，
   > 确认热点在别处。

2. **重建跑在渲染线程上**
   即使 0.61 秒，相机一动也会整帧卡住。改成后台线程生成网格，主线程只做一次
   上传（约 10ms）。实测自动漫游全程 **60 FPS 不掉帧**。

3. **Debug 构建慢 20~30 倍**
   Debug 下 4.9 秒 / 次，Release 0.6 秒。所以交互必须用 Release，程序会主动警告。

重建的触发条件：移动超过 150m 或转向超过 0.20 弧度。后台忙时只保留最新任务，
不会堆积。

---

## 目录结构与库划分

```
VulkanTerrainEngine/
  include/vte/               公共头文件（统一用 #include <vte/xxx/yyy.h>）
    terrain/                 noise.h  height_field.h  quadtree_lod.h  quad_mesh.h
    render/                  image.h  software_renderer.h
    vk/                      vulkan_renderer.h
    util/                    console_utf8.h
  src/
    terrain/*.cpp            vte_terrain 的实现
    render/*.cpp             vte_render  的实现（软件光栅器）
    vk/vulkan_renderer.cpp   vte_vk      的实现（实时渲染）
    terrain_test.cpp         算法测试 + 软件出图
    vulkan_main.cpp          实时地形窗口入口
  shaders/                   terrain.vert / terrain.frag（GLSL）
  main.cpp                   环境验证程序
  output/                    所有生成图片（不入版本库）
  CMakeLists.txt  CMakePresets.json  .gitignore
  third_party/glfw            GLFW 3.4.0（含预编译库）
  third_party/glm             GLM 1.0.0（header-only）
```

### 四个库

| 库 | 内容 | 依赖 |
|---|---|---|
| `vte_util` | 控制台 UTF-8（头文件库） | 无 |
| `vte_terrain` | 噪声 / 高度场 / 四叉树 LOD / 四边形网格 | 仅 C++ 标准库 |
| `vte_render` | 软件光栅器 + PPM 输出 | `vte_terrain` |
| `vte_vk` | Vulkan 实时渲染器 | `vte_terrain` + Vulkan + GLFW + GLM |

`vte_vk` 依赖 Vulkan/GLFW 是 **PRIVATE** 的 —— `vulkan_renderer.h` 里不出现
任何 Vulkan 类型，上层只需调 `vte::vk::RunTerrainWindow(cfg)`。

`vte_terrain` 刻意**不依赖图形栈**：以后做 node-addon-api 绑定或换 D3D/Metal
后端时可以直接复用。

### 四个可执行文件

| 程序 | 作用 |
|---|---|
| `vulkan_terrain` | **实时地形窗口**（W/A/S/D 漫游，Esc 退出） |
| `terrain_test` | 71 项算法检查 + 输出 PPM 预览图 |
| `terrain_gen` | **按预设生成受约束的高度图**（草原/丘陵/山地），带自检、自动重试、PNG/RAW 导出；双击 = 交互模式，填地形码（如 `H-42`） |
| `env_check` | 环境验证（Vulkan + GLFW 全链路自检） |

> 地形预设的尺度假设、验收标准、参数表与自检结果见
> [地形预设-尺度与验收.md](地形预设-尺度与验收.md)。

> `env_check` 就是早期那个"环境自检"程序（`main.cpp`），它只会弹一个空窗口来验证
> 交换链是否正常。以前它叫 `VulkanTerrain`，和实时窗口的 `vulkan_terrain` 只差一个
> 下划线，结果就是：VS 记住的启动项目总启动到它、F5 看到空窗口，以及它正在跑时
> 编译报 `LNK1104 无法打开该文件`。现在名字分开了。

> 构建系统只有 CMake 一套。需要 VS 图形界面时开 CMake 生成的
> `build\VulkanTerrain.slnx`，启动项目已设为 `vulkan_terrain`。

---

## 关于 Vulkan 版本：请务必读这一段

本机实测：**显卡只支持 Vulkan 1.2.133，而 SDK 头文件是 1.4.357。**

```
设备:        AMD Radeon(TM) RX Vega 10 Graphics
apiVersion:  1.2.133          <-- 设备上限
SDK 头文件:  1.4.357          <-- 头文件更新
```

这意味着：

- ✅ 请求实例时用 `VK_API_VERSION_1_0` 或 `1_2`
- ❌ 写死 `VK_API_VERSION_1_4` → `vkCreateInstance` 返回
  `VK_ERROR_INCOMPATIBLE_DRIVER` (-42)

**能调用什么函数取决于头文件，能不能跑取决于设备。** 用 1.3/1.4 的新特性
（如 `vkCmdBeginRendering` 动态渲染、mesh shader）之前，必须先用
`vkEnumerateInstanceVersion` / `VkPhysicalDeviceProperties::apiVersion` 检查。

`main.cpp` 里就是这么做的，可以直接当模板。

---

## 关于 C++ 标准：不要选「ISO C++23」

本机 MSVC 19.51.36256 实测（用 `static_assert` 逐标准真实编译读取宏值）：

| 编译选项 | `_MSVC_LANG` | 实际生效 |
|---|---|---|
| `/std:c++20` | `202002L` | **C++20** ✅ |
| `/std:c++23` | `201402L` | **⚠️ 静默退回 C++14** |
| `/std:c++latest` | `202400L` | C++23（预览） |

MSVC 19.51 **不认识 `c++23` 这个拼写**，只发一条 `warning D9002` 然后按 C++14 编译。
所以本项目固定用 **C++20**。想用 C++23 特性请显式改用 `/std:c++latest`，不要选「ISO C++23」。

---

## 依赖说明

`third_party/` 里的依赖**随仓库提交**，保证换机器也能一次配好。

- **GLFW 3.4.0**：官方 `bin` 包只有预编译库，**没有源码**（无 `src/`、无 `CMakeLists.txt`），
  所以只能链接 `lib-vc2022\glfw3.lib`，不能用 `add_subdirectory`。
  各 lib 对应的运行时（`dumpbin /directives` 实测）：
  - `glfw3.lib` → `/DEFAULTLIB:MSVCRT`（对应 `/MD`）
  - `glfw3_mt.lib` → `/DEFAULTLIB:LIBCMT`（对应 `/MT`）
  - `glfw3dll.lib` → 无 CRT 记录，是 `glfw3.dll` 的导入库

  工程统一用 `/MD` 以对齐 `glfw3.lib`，否则会报 `LNK4098`。

- **GLM 1.0.0**：header-only。注意实际版本是 **1.0.0**，不是 1.0.1。

  包含路径有个坑：`glm.hpp` 在 `third_party/glm/glm.hpp`（解压后的仓库内容），
  所以 `#include <glm/glm.hpp>` 的**包含目录必须是 `third_party`**（父目录），
  填 `third_party/glm` 会解析成 `third_party/glm/glm/glm.hpp` —— 找不到。
  以前没用 GLM 时这个错一直没暴露，接入 Vulkan 时才炸出来。

---

## 已知坑（都已在构建脚本里绕开）

1. **`/external:I` 陷阱**：CMake 的 `FindVulkan` 把 SDK 头目录以 `/external:I` 注入，
   而 MSVC 要求 `/external:I` 必须配 `/external:W`，否则：
   ```
   warning D9007: "/external:I" 需要 "/external:W"; 选项被忽略
   fatal error C1083: 无法打开包括文件: "vulkan/vulkan.h"
   ```
   本工程因此**不用** `find_package(Vulkan)`，改为自己拼 `$ENV{VULKAN_SDK}` 走普通 `/I`。

2. **`GLFW_INCLUDE_VULKAN` 无效**：GLFW 的 `bin` 包缺少构建时生成的 `glfw3_config.h`，
   导致 `glfw3.h` 里依赖该宏的分支不生效。必须自己显式
   `#include <vulkan/vulkan.h>`，且放在 `glfw3.h` 之前。

3. **中文源码必须存成 UTF-8 with BOM**：本机代码页是 936，无 BOM 的中文源文件会触发
   `warning C4819`，并且**真的会破坏预处理**导致 `vulkan.h` 找不到。

4. **只能用 x64**：`glfw3.dll` 和 `vulkan-1.lib` 都只有 64 位版本。
   x86 会报 `LNK2019: 无法解析的外部符号 _vkCreateInstance@12`
   （`@12` 是 32 位 stdcall 名字修饰）。

---

## 验证当前环境

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\env-selfcheck.ps1
```

只读脚本，不修改任何环境变量或工程文件。检查 VS2026/MSVC（含真实的 C++ 标准支持）、
Vulkan SDK、GLFW、GLM、cmake/conan/python 版本、项目结构。
报告输出到 `env-selfcheck-report.txt`。

---

## 路线图

- [x] 环境验证（GLFW → Vulkan loader → 物理设备 → 队列族 → 交换链 → 窗口表面）
- [x] 交换链 + 渲染循环骨架
- [x] 程序化噪声（Perlin / Simplex / FBM）
- [x] 四叉树 LOD 与分块调度
- [x] 地形网格生成 + GPU 上传
- [x] 线框模式（`G` 键 / `--wireframe`）
- [ ] OBJ / FBX 导出
- [ ] 通过 node-addon-api 集成到 Node.js

## 许可证

[MIT](LICENSE) © 2026 E-whatUp

