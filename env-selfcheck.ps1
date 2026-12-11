#requires -version 5.1
<#
    VulkanTerrainEngine - 环境自检脚本 v2 (read-only)
    只读取环境信息 + 检查文件是否存在, 不修改任何配置
    用法见文件末尾
#>

$ErrorActionPreference = 'Continue'
$ProgressPreference    = 'SilentlyContinue'

# ---------- 输出收集 ----------
$script:Report = New-Object System.Collections.Generic.List[string]
function W([string]$t = '') { Write-Host $t; $script:Report.Add($t) }
function Sec([string]$t)    { W ''; W ('=' * 72); W $t; W ('=' * 72) }
function P([string]$t)      { W $t }
function OK([string]$t)     { W ('  [OK]   ' + $t) }
function BAD([string]$t)    { W ('  [MISS] ' + $t) }
function WARN([string]$t)   { W ('  [WARN] ' + $t) }
function KV([string]$k, $v) {
    if ($null -eq $v -or "$v" -eq '') { $v = '<empty/null>' }
    W ('  {0,-30} = {1}' -f $k, $v)
}
function Get-Ver([string]$exe, [string[]]$argList) {
    try {
        $c = Get-Command $exe -ErrorAction SilentlyContinue
        if (-not $c) { return @('<不在 PATH>', '') }
        $v = (& $c.Source @argList 2>&1 | Select-Object -First 1) -as [string]
        return @($c.Source, ($v -as [string]).Trim())
    } catch { return @($exe, '<调用失败>') }
}
function Test-PathLine([string]$label, [string]$p) {
    $full = $p
    try { $full = [System.IO.Path]::GetFullPath($p) } catch { }
    if (Test-Path -LiteralPath $p) {
        $item = Get-Item -LiteralPath $p -ErrorAction SilentlyContinue
        if ($item -and $item.PSIsContainer) {
            $n = @(Get-ChildItem -LiteralPath $p -Force -ErrorAction SilentlyContinue).Count
            OK ($label + ' -> ' + $full + '  (目录, ' + $n + ' 项)')
        } else {
            OK ($label + ' -> ' + $full + '  (' + $item.Length + ' bytes)')
        }
        return $true
    }
    BAD ($label + ' -> ' + $full + '  不存在')
    return $false
}

# ---------- 可配置路径 (按上一轮自检发现的实际布局) ----------
$GLFW_ROOT = 'C:\Users\Administrator\Desktop\老大\新建文件夹\glfw-3.4.bin.WIN64'
$GLM_DIR   = 'C:\Users\Administrator\Desktop\老大\新建文件夹\glm'
$PROJ      = 'C:\Users\Administrator\source\repos\VulkanTerrainEngine'
$LIBSUB    = 'lib-vc2022'

W 'VulkanTerrainEngine 环境自检报告 (v2)'
KV '生成时间' (Get-Date -Format 'yyyy-MM-dd HH:mm:ss')
KV '计算机名' $env:COMPUTERNAME
KV '当前用户' $env:USERNAME
KV 'PowerShell 版本' $PSVersionTable.PSVersion.ToString()
try {
    $os = Get-CimInstance Win32_OperatingSystem
    KV '操作系统' ($os.Caption + ' build ' + $os.BuildNumber)
} catch { }

# ============================================================
Sec '1. Visual Studio 2026 Insiders / MSVC 编译器'
# ============================================================
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
KV 'vswhere.exe' $vswhere
$bestToolset = $null
if (Test-Path -LiteralPath $vswhere) {
    try {
        $inst = @((& $vswhere -all -prerelease -products * -format json 2>$null | Out-String) | ConvertFrom-Json)
        P ('  发现 VS 实例数: ' + $inst.Count)
        foreach ($i in $inst) {
            W ''
            KV '  displayName'     $i.displayName
            KV '  installationPath' $i.installationPath
            KV '  version'         $i.installationVersion
            KV '  productDisplayVersion' $i.catalog.productDisplayVersion
            KV '  isPrerelease'    $i.isPrerelease
            KV '  productId'       $i.productId
            $vcRoot = Join-Path $i.installationPath 'VC\Tools\MSVC'
            if (Test-Path -LiteralPath $vcRoot) {
                $vers = @(Get-ChildItem -LiteralPath $vcRoot -Directory | Sort-Object Name)
                foreach ($v in $vers) {
                    $cl = Join-Path $v.FullName 'bin\Hostx64\x64\cl.exe'
                    if (Test-Path -LiteralPath $cl) { OK ('  MSVC 工具集 ' + $v.Name) } else { WARN ('  MSVC ' + $v.Name + ' 缺 cl.exe') }
                }
                if ($vers.Count -gt 0) { $bestToolset = ($vers | Select-Object -Last 1).FullName }
            } else { BAD '  找不到 VC\Tools\MSVC (C++ 工作负载可能未装)' }
            $vcvars = Join-Path $i.installationPath 'VC\Auxiliary\Build\vcvars64.bat'
            Test-PathLine '  vcvars64.bat' $vcvars | Out-Null
            if (Test-Path -LiteralPath $vcvars) {
                $probe = Join-Path $env:TEMP ('vt_env_' + [guid]::NewGuid().ToString('N').Substring(0,6) + '.bat')
                @(
                    '@echo off'
                    ('call "' + $vcvars + '" >nul 2>&1')
                    'echo INCLUDE=%INCLUDE%'
                    'echo LIB=%LIB%'
                    'echo VCToolsInstallDir=%VCToolsInstallDir%'
                    'echo WindowsSDKVersion=%WindowsSDKVersion%'
                ) | Set-Content -LiteralPath $probe -Encoding ASCII
                $envOut = ''
                try { $envOut = & cmd.exe /c $probe 2>&1 | Out-String } catch { WARN ('  vcvars 解析失败: ' + $_.Exception.Message) }
                foreach ($line in ($envOut -split "`r?`n")) {
                    if ($line -match '^(INCLUDE|LIB|VCToolsInstallDir|WindowsSDKVersion)=(.*)$') {
                        $k = $Matches[1]; $v = $Matches[2]
                        if ($k -eq 'WindowsSDKVersion' -or $k -eq 'VCToolsInstallDir') { KV ('  ' + $k) $v }
                        else { KV ('  ' + $k + ' 条目数') (($v -split ';' | Where-Object { $_ }).Count) }
                    }
                }
                Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue
            }
        }
    } catch { WARN ('  vswhere 解析失败: ' + $_.Exception.Message) }
} else { WARN '  未找到 vswhere.exe' }

$sdkInc = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\Include'
if (Test-Path -LiteralPath $sdkInc) {
    $sdks = @(Get-ChildItem -LiteralPath $sdkInc -Directory | Sort-Object Name)
    OK ('  Windows SDK: ' + (($sdks | ForEach-Object { $_.Name }) -join ', '))
} else { WARN '  未找到 Windows SDK' }

W ''
P '  实际调用 cl.exe 编译探针, 逐标准读取 _MSC_VER / _MSVC_LANG ...'
if (-not $bestToolset) { WARN '  未定位 MSVC 工具集, 跳过' }
else {
    $vcvars = Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $bestToolset))) 'Auxiliary\Build\vcvars64.bat'
    $tmp = Join-Path $env:TEMP ('vt_probe_' + [guid]::NewGuid().ToString('N').Substring(0,8))
    New-Item -ItemType Directory -Path $tmp -Force | Out-Null
    $src = Join-Path $tmp 'probe.cpp'
    # 用 static_assert 把宏字符串化打进诊断信息 —— 这是唯一可靠的读取方式
    # (/EP /d1PP 不会 dump 宏; /Zs 不真正应用 /std, 会给出假阳性)
    @'
#define STR(x) #x
#define S2(x) STR(x)
static_assert(false, "PROBE MSVC=" S2(_MSC_VER) " FULL=" S2(_MSC_FULL_VER) " LANG=" S2(_MSVC_LANG));
int main(){return 0;}
'@ | Set-Content -LiteralPath $src -Encoding ASCII

    $batch = Join-Path $tmp 'run.bat'
    $standards = @('c++14','c++17','c++20','c++23','c++latest','(默认,不加 /std)')
    $lines = @(
        '@echo off'
        ('call "' + $vcvars + '" >nul 2>&1')
        ('cd /d "' + $tmp + '"')
        'echo CLVER:'
        'cl 2>&1 | findstr /C:"Version"'
        'echo STD_PROBE:'
    )
    $idx = 0
    foreach ($std in $standards) {
        $idx++
        $flag = if ($std -like '(*') { '' } else { ' /std:' + $std }
        $lines += ('cl /nologo /EHsc /c' + $flag + ' probe.cpp > std' + $idx + '.txt 2>&1')
    }
    $lines += 'echo END'
    $lines | Set-Content -LiteralPath $batch -Encoding ASCII
    $raw = ''
    try { $raw = & cmd.exe /c $batch 2>&1 | Out-String } catch { WARN ('  探针失败: ' + $_.Exception.Message) }
    foreach ($l in ($raw -split "`r?`n")) { if ($l -match 'Version') { P ('  ' + $l.Trim()) } }
    for ($j = 1; $j -le $standards.Count; $j++) {
        $f = Join-Path $tmp ("std$j.txt")
        $txt = ''
        if (Test-Path -LiteralPath $f) { $txt = Get-Content -LiteralPath $f -Raw -Encoding Default -ErrorAction SilentlyContinue }
        $d9002 = if ($txt -match 'D9002') { '  <== 警告: 该 /std 选项被忽略!' } else { '' }
        if ($txt -match 'MSVC=\d+\s+FULL=\d+\s+LANG=\d+L') {
            P ('    {0,-18} -> {1}{2}' -f $standards[$j-1], $Matches[0].Trim(), $d9002)
        } else {
            P ('    {0,-18} -> (未取到宏值){1}' -f $standards[$j-1], $d9002)
        }
    }
    W '  判读: LANG=201402L→C++14, 201703L→C++17, 202002L→C++20, 202302L/202400L→C++23'
    W '        出现 D9002 表示该 /std 值不被此编译器识别, 会静默退回C++14 —— 别用它'
    Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
}

# ============================================================
Sec '2. Vulkan SDK'
# ============================================================
$vk = $env:VULKAN_SDK
KV 'VULKAN_SDK (本进程)'      $vk
KV 'VULKAN_SDK (用户级持久)'  ([Environment]::GetEnvironmentVariable('VULKAN_SDK','User'))
KV 'VULKAN_SDK (系统级持久)'  ([Environment]::GetEnvironmentVariable('VULKAN_SDK','Machine'))
KV 'VK_SDK_PATH'     $env:VK_SDK_PATH
KV 'VK_LAYER_PATH'   $env:VK_LAYER_PATH
KV 'PATH 中 vulkan 项' (($env:PATH -split ';' | Where-Object { $_ -match 'vulkan' }) -join ' | ')
W ''
if ($vk) {
    P ('  检查 SDK 根: ' + $vk)
    Test-PathLine '    Include\vulkan\vulkan.h'       (Join-Path $vk 'Include\vulkan\vulkan.h')       | Out-Null
    Test-PathLine '    Include\vulkan\vulkan.hpp'     (Join-Path $vk 'Include\vulkan\vulkan.hpp')     | Out-Null
    Test-PathLine '    Include\vulkan\vulkan_win32.h' (Join-Path $vk 'Include\vulkan\vulkan_win32.h') | Out-Null
    Test-PathLine '    Lib\vulkan-1.lib'              (Join-Path $vk 'Lib\vulkan-1.lib')              | Out-Null
    Test-PathLine '    Bin\glslc.exe'                 (Join-Path $vk 'Bin\glslc.exe')                 | Out-Null
    Test-PathLine '    Bin\glslangValidator.exe'      (Join-Path $vk 'Bin\glslangValidator.exe')      | Out-Null
    $hh = Join-Path $vk 'Include\vulkan\vulkan.h'
    if (Test-Path -LiteralPath $hh) {
        $m = Select-String -LiteralPath $hh -Pattern 'VK_HEADER_VERSION\s+(\d+)' -AllMatches | Select-Object -First 1
        if ($m) { KV '    vulkan.h VK_HEADER_VERSION' $m.Matches[0].Groups[1].Value }
    }
    P ('    SDK 是否自带 Bin\vulkan-1.dll: ' + (Test-Path -LiteralPath (Join-Path $vk 'Bin\vulkan-1.dll')))
}
W ''
P '  系统 Vulkan loader:'
Test-PathLine '    System32\vulkan-1.dll' (Join-Path $env:SystemRoot 'System32\vulkan-1.dll') | Out-Null
foreach ($k in @('HKLM:\SOFTWARE\Khronos\Vulkan\Drivers','HKLM:\SOFTWARE\WOW6432Node\Khronos\Vulkan\Drivers','HKCU:\SOFTWARE\Khronos\Vulkan\Drivers')) {
    if (Test-Path $k) {
        $d = @(Get-ChildItem $k -ErrorAction SilentlyContinue)
        OK ('    ICD 注册表 ' + $k + ' -> ' + $d.Count + ' 个')
        foreach ($x in $d) { P ('        ' + $x.PSChildName) }
    } else { P ('    无 ' + $k) }
}
try { Get-CimInstance Win32_VideoController | ForEach-Object { P ('    显卡: ' + $_.Name + ' | 驱动 ' + $_.DriverVersion) } } catch { }
$vi = if ($vk) { Join-Path $vk 'Bin\vulkaninfoSDK.exe' } else { $null }
if ($vi -and (Test-Path -LiteralPath $vi)) {
    W ''
    P '  vulkaninfoSDK --summary (设备真实能力, 决定 apiVersion 能填多少):'
    try {
        $sum = & $vi --summary 2>&1 | Out-String
        foreach ($l in ($sum -split "`r?`n")) {
            if ($l -match 'deviceName|apiVersion|driverVersion|deviceType|driverName') { P ('    ' + $l.Trim()) }
        }
    } catch { WARN '    vulkaninfoSDK 调用失败' }
}

# ============================================================
Sec '3. GLFW'
# ============================================================
Test-PathLine 'GLFW 根目录' $GLFW_ROOT | Out-Null
Test-PathLine '  include\GLFW\glfw3.h'       (Join-Path $GLFW_ROOT 'include\GLFW\glfw3.h')       | Out-Null
Test-PathLine '  include\GLFW\glfw3native.h' (Join-Path $GLFW_ROOT 'include\GLFW\glfw3native.h') | Out-Null
$glfwLibDir = Join-Path $GLFW_ROOT $LIBSUB
Test-PathLine ('  ' + $LIBSUB + '\glfw3.lib')    (Join-Path $glfwLibDir 'glfw3.lib')    | Out-Null
Test-PathLine ('  ' + $LIBSUB + '\glfw3dll.lib') (Join-Path $glfwLibDir 'glfw3dll.lib') | Out-Null
Test-PathLine ('  ' + $LIBSUB + '\glfw3.dll')    (Join-Path $glfwLibDir 'glfw3.dll')    | Out-Null
W ''
P '  GLFW 根下所有 lib-* 子目录:'
Get-ChildItem -LiteralPath $GLFW_ROOT -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -like 'lib*' } | ForEach-Object {
        P ('    ' + $_.Name + ' -> ' + ((Get-ChildItem -LiteralPath $_.FullName -File | ForEach-Object { $_.Name }) -join ', '))
    }
$gh = Join-Path $GLFW_ROOT 'include\GLFW\glfw3.h'
if (Test-Path -LiteralPath $gh) {
    Select-String -LiteralPath $gh -Pattern '#define GLFW_VERSION_(MAJOR|MINOR|REVISION)\s+(\d+)' | ForEach-Object { P ('    ' + $_.Line.Trim()) }
}

# ============================================================
Sec '4. GLM'
# ============================================================
P ('  你描述的是 glm-1.0.1-light; 实际磁盘上是: ' + $GLM_DIR)
Test-PathLine 'GLM 目录(实际)' $GLM_DIR | Out-Null
foreach ($p in @('glm.hpp','common.hpp','ext.hpp','gtc\matrix_transform.hpp','gtc\type_ptr.hpp','gtc\quaternion.hpp','gtx\euler_angles.hpp','detail\setup.hpp','detail\type_quat.hpp')) {
    Test-PathLine ('  ' + $p) (Join-Path $GLM_DIR $p) | Out-Null
}
$gs = Join-Path $GLM_DIR 'detail\setup.hpp'
if (Test-Path -LiteralPath $gs) {
    W ''
    P '  GLM 版本宏:'
    Select-String -LiteralPath $gs -Pattern '#define GLM_VERSION_(MAJOR|MINOR|PATCH|COMPLETE)' | ForEach-Object { P ('    ' + $_.Line.Trim()) }
}
W ''
$nested = Join-Path $GLM_DIR 'glm\glm.hpp'
P ('  是否已含 glm\glm.hpp 子目录(标准安装布局): ' + (Test-Path -LiteralPath $nested))
if (-not (Test-Path -LiteralPath $nested)) {
    WARN '  当前是"解压后仓库内容"布局 => 包含目录填父目录本身即可, #include <glm/glm.hpp> 照样能用'
}

# ============================================================
Sec '5. 构建工具链版本'
# ============================================================
foreach ($t in @(@('cmake',@('--version')), @('conan',@('--version')), @('python',@('--version')), @('py',@('--version')), @('ninja',@('--version')), @('git',@('--version')))) {
    $r = Get-Ver $t[0] $t[1]
    KV ($t[0] + ' 路径') $r[0]
    KV ($t[0] + ' 版本') $r[1]
}
$pipVer = '<失败>'
try { $pipVer = ((& python -m pip --version 2>&1 | Out-String).Trim()) } catch { }
KV 'pip 版本' $pipVer
$pyExe = '<失败>'
try { $pyExe = ((& python -c "import sys;print(sys.executable)" 2>&1 | Out-String).Trim()) } catch { }
KV 'python 实际 exe' $pyExe
W ''
P '  cmake 能识别的 Visual Studio 生成器:'
try { (& cmake --help 2>&1) | Select-String -Pattern '^\s*\*?\s*Visual Studio' | ForEach-Object { P ('    ' + $_.Line.Trim()) } } catch { }
W ''
P '  conan 2 缓存的包 (以前成功装过什么):'
try {
    $cp = Join-Path $env:USERPROFILE '.conan2\p'
    if (Test-Path -LiteralPath $cp) {
        $pkgs = Get-ChildItem -LiteralPath $cp -Directory
        foreach ($d in $pkgs) {
            $meta = Join-Path $d.FullName 'e\conanfile.py'
            $nm = $d.Name
            if (Test-Path -LiteralPath $meta) {
                $nm = (Select-String -LiteralPath $meta -Pattern '^\s*name\s*=\s*"(.+?)"' | Select-Object -First 1)
                if ($nm) { $nm = $nm.Matches[0].Groups[1].Value } else { $nm = $d.Name }
            }
            P ('    ' + $nm)
        }
    } else { P '    (无 .conan2\p 缓存)' }
} catch { }
W ''
P '  conan profile:'
$ErrorActionPreference = 'SilentlyContinue'
$prof = & conan profile list 2>$null | Out-String
$ErrorActionPreference = 'Continue'
foreach ($l in ($prof -split "`r?`n")) { if ($l.Trim()) { P ('    ' + $l.Trim()) } }

# ============================================================
Sec '6. 项目实际内容'
# ============================================================
Test-PathLine '项目根' $PROJ | Out-Null
if (Test-Path -LiteralPath $PROJ) {
    W ''
    P '  文件清单 (排除 .vs):'
    Get-ChildItem -LiteralPath $PROJ -Recurse -Force -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\\.vs\\' } |
        ForEach-Object { P ('    ' + $_.FullName.Substring($PROJ.Length).TrimStart('\') + $(if ($_.PSIsContainer) { '\' } else { '' })) }
    W ''
    foreach ($f in @('main.cpp','CMakeLists.txt','CMakePresets.json','conanfile.txt','conanfile.py','vcpkg.json','.gitignore','VulkanTerrainEngine.vcxproj','VulkanTerrainEngine.slnx','VulkanTerrainEngine.sln')) {
        $p = Join-Path $PROJ $f
        if (Test-Path -LiteralPath $p) { OK ($f + '  存在') } else { P ('    ' + $f + '  不存在') }
    }
}

# ============================================================
Sec '7. 兜底搜索 (精确文件名, 不刷屏)'
# ============================================================
$roots = @('C:\Users\Administrator\Desktop','C:\Users\Administrator\Downloads','C:\VulkanSDK','C:\Libraries','C:\SDK','C:\dev','D:\','E:\') | Where-Object { Test-Path -LiteralPath $_ }
P ('  搜索根: ' + ($roots -join ', '))
foreach ($n in @('glfw3.h','glm.hpp','vulkan-1.lib')) {
    W ''
    P ('  查找 ' + $n + ' :')
    $hit = $false
    foreach ($r in $roots) {
        $found = @(Get-ChildItem -LiteralPath $r -Recurse -Depth 5 -File -Filter $n -ErrorAction SilentlyContinue |
                   Where-Object { $_.FullName -notmatch '\\(node_modules|\.git|\.vs|\.conan2|AppData|Windows|ProgramData|DirectXTK)\\' })
        foreach ($f in ($found | Select-Object -First 6)) { P ('    ' + $f.FullName); $hit = $true }
        if ($found.Count -gt 6) { P ('    ... 另有 ' + ($found.Count - 6) + ' 个') }
        if ($hit) { break }
    }
    if (-not $hit) { WARN '    未找到' }
}
W ''
P '  C:\ 根一级目录:'
Get-ChildItem -LiteralPath 'C:\' -Directory -ErrorAction SilentlyContinue | ForEach-Object { P ('    ' + $_.Name) }

# ============================================================
Sec '8. 磁盘'
# ============================================================
Get-PSDrive -PSProvider FileSystem | Where-Object { $_.Used } |
    ForEach-Object { P ('  ' + $_.Name + ': 剩余 ' + [math]::Round($_.Free/1GB,1) + ' GB / 共 ' + [math]::Round((($_.Used+$_.Free)/1GB),1) + ' GB') }

# ---------- 保存报告 ----------
# 报告写在脚本所在目录 (也就是项目根), 不再散落到桌面。
# 用 $PSScriptRoot 而不是当前工作目录, 这样从任何地方调用都落在项目里。
$outDir  = if ($PSScriptRoot) { $PSScriptRoot } else { (Get-Location).Path }
$outFile = Join-Path $outDir 'env-selfcheck-report.txt'
$script:Report | Set-Content -LiteralPath $outFile -Encoding UTF8
Write-Host ''
Write-Host ('报告已保存: ' + $outFile) -ForegroundColor Green
Write-Host '把控制台输出整段贴回给 DeepSeek Harness。' -ForegroundColor Cyan

<# ---------------- 用法 ----------------
powershell -NoProfile -ExecutionPolicy Bypass -File "C:\Users\Administrator\source\repos\VulkanTerrainEngine\env-selfcheck.ps1"

只读脚本: 不改任何环境变量/工程文件。会在 %TEMP% 建临时目录编译探针, 结束自动删除。
报告输出到脚本同目录的 env-selfcheck-report.txt。
------------------------------------------------ #>
