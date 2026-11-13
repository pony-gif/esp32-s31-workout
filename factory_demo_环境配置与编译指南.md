# factory_demo 环境配置与编译指南

> **工程**：`factory_demo`（开发板 **ESP32_S31_RedHare5**，赤兔五号 / RedHare5 PCB，由乐鑫原厂 ESP32_S31_KORVO 二次开发）
> **基线**：ESP-IDF **v6.2.0**，目标芯片 **esp32s31**（`sdkconfig`：`CONFIG_IDF_INIT_VERSION="6.2.0"`、`CONFIG_IDF_TARGET="esp32s31"`）
> **定位**：环境原理、配置与排错。只想尽快「编译 + 烧录」→ 直接看 §6（激活）与 §7（编译烧录）；工程总览见仓库根目录 `README.md`。
> **写法**：正文只用占位符（`<IDF_PATH>` / `<TOOLS_PATH>` / `<PYENV>` / `<PY>` / `<PROJECT>` / `<COMx>`）。
> 换机器时只改 §1 的表，再把命令里的占位符替换成实际值。

---

## 1. 参数表（每台机器填一次）

| 占位符 | 含义 | 当前机器（2026-09-28 核对） | 另一台机器（存档值） |
|---|---|---|---|
| `<IDF_PATH>` | ESP-IDF 安装目录 | `E:\esp-idf-masterV61UP\esp-idf-master` | `D:\esp-s31\esp-idf-master` |
| `<TOOLS_PATH>` | 工具链 / Python 环境根目录（即 `IDF_TOOLS_PATH`，默认 `%USERPROFILE%\.espressif`） | `C:\Users\lzh260210\.espressif` | `D:\programs\Espressif` |
| `<PYENV>` | ESP-IDF 的 Python 虚拟环境（位于 `<TOOLS_PATH>\python_env\` 下） | `idf6.2_py3.10_env`（Python 3.10.11） | `idf6.2_py3.12_env`（Python 3.12.3） |
| `<PY>` | 该虚拟环境里的解释器 | `<TOOLS_PATH>\python_env\idf6.2_py3.10_env\Scripts\python.exe` | 同结构 |
| `<PROJECT>` | 工程目录（含 `CMakeLists.txt` 的那一层） | `E:\esp-idf-masterV61UP\esp-dev-Red-Hare-5_fullTestV3\factory_demo` | `D:\esp-s31\esp-dev-Red-Hare-5_fullTestV1\examples\ ESP32_S31_RedHare5\examples\factory_demo` |
| `<COMx>` | 开发板串口 | 未插板（查询方法见 §8） | `COM23`（USB-SERIAL CH340K） |

---

## 2. 概念：ESP-IDF 与工程的关系

| 对象 | 角色 | 类比 | 要点 |
|---|---|---|---|
| `<IDF_PATH>`（`esp-idf-master`） | 开发框架 + 工具链 + SDK 库 | JDK / Python 解释器 | **只装一份，所有工程共用**；自带的 `examples/` 只是官方示例，别把它当成"你的工程" |
| `<PROJECT>`（`factory_demo`） | 你的应用代码 | Java 项目 / Python 脚本 | 调用 ESP-IDF 提供的 API 实现功能 |

结论：多个 ESP32 工程共用同一个 ESP-IDF，只占一份磁盘（约 5~10 GB）、版本天然统一；只有当工程依赖**不同大版本**（如 v5.x 与 v6.x）时才需要装第二份。

---

## 3. 版本基线与硬性约束

实测工具链：

| 组件 | 版本 | 说明 |
|---|---|---|
| ESP-IDF | v6.2.0 | `idf.py --version` |
| 交叉编译器 | `riscv32-esp-elf-gcc` **16.1.0**（`esp-16.1.0_20260609`） | esp32s31 是 RISC-V 内核 |
| CMake / Ninja | 4.0.3 / 1.12.1 | 构建后端 |
| esptool | **≥ 5.3.1** 才能识别 `esp32s31`（实测 5.3.1、5.4.0 均可） | 烧录 / 整片写 |
| Python | `<PYENV>`（3.10 / 3.12 皆可） | 由 `install.ps1` 创建 |

硬性约束（违反必失败）：

1. **路径必须纯英文**：工程或 ESP-IDF 放到中文目录会报 `Assembler messages: Fatal error: can't create ...`（esp32s31 的汇编器/链接器处理不了非 ASCII 路径）。
2. **不要用旧版 ESP-IDF 编译本工程**：`sdkconfig` 基于 v6.2.0；旧版（如 `...\frameworks\esp-idf-v5.4.1`）可以保留给别的工程，但不能用于本工程。
3. **不要给 ESP-IDF 或工程目录改名 / 搬家**：路径写死在脚本、`.vscode`、`build` 缓存里。
4. **串口独占**：不要同时开多个烧录 / 监控窗口。

---

## 4. 首次安装 / 换机（装一次即可）

```powershell
<IDF_PATH>\install.ps1        # 工具链缺失时执行；本机已装好 → 跳过
```

**结果**：工具链装到 `<TOOLS_PATH>\tools\`（riscv32-esp-elf、xtensa-esp-elf、cmake、ninja、openocd、esp-idf-configdep、esptool 等），并在 `<TOOLS_PATH>\python_env\` 下创建虚拟环境 `<PYENV>`。

> 一键脚本版（原机器放在 `<IDF_PATH>\`）：`idf_install.cmd` —— 走 `dl.espressif.cn` 镜像装工具链、走国内 PyPI 镜像建虚拟环境。

---

## 5. 环境变量（可选但推荐）

| 变量 | 值 | 作用 |
|---|---|---|
| `IDF_PATH` | `<IDF_PATH>` | 让 `CMakeLists.txt` 通过 `$ENV{IDF_PATH}` 找到 `<IDF_PATH>\tools\cmake\project.cmake` |
| `IDF_TOOLS_PATH` | `<TOOLS_PATH>` | 指定工具链 / Python 环境根目录，显式设置可避免版本升级后路径漂移 |

设置方式（二选一），设完**必须关闭并重开所有终端与 VS Code**：

- **GUI**：`Win+R` → `sysdm.cpl` → 高级 → 环境变量 → 用户变量 → 新建上面两项。
- **命令行**（管理员 PowerShell）：

```powershell
[Environment]::SetEnvironmentVariable("IDF_PATH", "<IDF_PATH>", "User")
[Environment]::SetEnvironmentVariable("IDF_TOOLS_PATH", "<TOOLS_PATH>", "User")

# 验证
[Environment]::GetEnvironmentVariable("IDF_PATH", "User")
[Environment]::GetEnvironmentVariable("IDF_TOOLS_PATH", "User")
```

> 不设也能编译：`idf_*.cmd` 一键脚本会自行设置 `IDF_PATH` / `IDF_TOOLS_PATH` / 镜像源，始终指向 v6.2.0。

## 6. 每次编译前：激活 ESP-IDF 环境

`idf.py` 依赖激活后的环境变量，**每个新终端都要激活一次**：

```powershell
<IDF_PATH>\export.ps1        # PowerShell；CMD 用 export.bat
echo $env:IDF_PATH           # 输出 <IDF_PATH> = 激活成功；为空 = 未激活
```

两个"未激活"的典型报错：

- `include could not find requested file: /tools/cmake/project.cmake` —— `IDF_PATH` 为空，路径被拼成了 `/tools/cmake/project.cmake`（缺少 ESP-IDF 前缀）。
- 直接用某个 python 调 `tools\idf.py`：`WARNING: The IDF_PYTHON_ENV_PATH is missing in environmental variables!`。

### 6.1 一劳永逸：PowerShell 自动激活

`notepad $PROFILE`（文件不存在时先 `New-Item -Path $PROFILE -Type File -Force`），在末尾追加：

```powershell
# ---- 自动激活 ESP-IDF v6.2.0 ----
if ((Test-Path '<IDF_PATH>\export.ps1') -and ($env:IDF_AUTO_ACTIVATE -ne '0')) {
    $env:IDF_TOOLS_PATH = '<TOOLS_PATH>'   # 必须在 export.ps1 之前，否则会去找默认的 %USERPROFILE%\.espressif
    $env:PYTHONUTF8 = '1'
    $env:PYTHONIOENCODING = 'utf-8'
    & '<IDF_PATH>\export.ps1'

    # PowerShell 里 idf.py 会先命中 <TOOLS_PATH>\tools\idf-exe\<ver>\idf.py.exe（启动器，--version 只报它自己的版本）。
    # 显式改用 IDF 自带 Python + tools\idf.py，行为与 cmd 中一致。
    if ($env:IDF_PYTHON_ENV_PATH -and $env:IDF_PATH) {
        function global:idf.py {
            & "$env:IDF_PYTHON_ENV_PATH\Scripts\python.exe" "$env:IDF_PATH\tools\idf.py" @args
        }
    }
}

# export.ps1 内部的 git 调用会报 fatal: No names found，清掉退出码，免得下游脚本误判
$global:LASTEXITCODE = 0
```

结果：以后每次打开 PowerShell 终端，环境自动就绪；`idf.py --version` 显示 `ESP-IDF v6.2.0`。

### 6.2 四个已知坑（结论，直接照做）

| 现象 | 原因 | 处理 |
|---|---|---|
| `$PROFILE` 报 `Unexpected token '}' in expression or statement` | 文件存成了**无 BOM 的 UTF-8**，Windows PowerShell 5.1 按 GBK 解码中文注释 | `$PROFILE` 必须另存为 **UTF-8 with BOM** |
| PowerShell 里 `idf.py --version` 显示 `v1.0.3` | `PATH` 先命中 `<TOOLS_PATH>\tools\idf-exe\<ver>\idf.py.exe` 启动器，它只报自己的版本 | 用 §6.1 的 `idf.py` 函数，或 `<PY> "<IDF_PATH>\tools\idf.py" --version`；cmd 里本来就正常显示 `ESP-IDF v6.2.0` |
| 激活后 `$LASTEXITCODE` 非 0，日志里 `fatal: No names found, cannot describe anything.` | `export.ps1` 内部调用 git 的输出 | profile 末尾加 `$global:LASTEXITCODE = 0` |
| 某个终端不想自动激活 | — | 启动前设 `$env:IDF_AUTO_ACTIVATE='0'`，或在 profile 中删掉该片段 |

## 7. 编译 / 烧录 / 监控

```powershell
cd <PROJECT>
idf.py build                     # 增量编译
idf.py -p <COMx> flash           # 烧录
idf.py -p <COMx> monitor         # 串口监控，退出：Ctrl + ]（Ctrl+C 退不掉）
idf.py build flash monitor       # 一条龙
```

| 命令 | 说明 | 场景 |
|---|---|---|
| `idf.py build` | 增量编译（CMake + Ninja，默认即增量，**无需额外参数**） | 日常改完代码 |
| `idf.py clean build` | 清除 `.o` 后全量重编 | 怀疑缓存有问题 |
| `idf.py fullclean` | 删除整个 `build` 目录 | 彻底重来 |
| `idf.py reconfigure` | 重新配置 CMake | 改过 `CMakeLists.txt` |
| `idf.py size` / `idf.py size-components` | 查看固件占用 | 内存 / 分区排查 |
| `idf.py menuconfig` | 图形化配置菜单 | 改 Kconfig 选项 |

结果参考（实测）：首次全量编译 **15~20 分钟**（约 797 个编译目标），之后增量 **10~60 秒**；3.26 MB 固件烧录约 **2 分钟**（460800 波特 + `--no-stub` 偏慢属正常）。编译中断（终端被关 / 电脑重启）后直接重跑即可，Ninja 会接着编，不必清 `build`。

### 7.1 一键脚本（放在 `<IDF_PATH>\`；当前机器未随包提供）

```cmd
idf_check_env.cmd             :: 环境自检：IDF / Python / GCC / esptool 版本
idf_install.cmd               :: 首次安装工具链（§4）
idf_build.cmd                 :: 只编译（增量）
idf_build_flash.cmd <COMx>    :: 编译 + 烧录（日常用这个）
idf_flash.cmd <COMx>          :: 只烧录（内部会先编译）
idf_flash_merged.cmd <COMx>   :: 烧整片合并固件（从 0x0 起，量产 / 恢复出厂用）
```

- 脚本自己激活 v6.2.0，双击或在任意终端（PowerShell / cmd）运行都行，不依赖系统环境变量，也不依赖终端类型。
- 编译其它工程：`idf_build.cmd "<其它工程目录>"`；也可先设 `IDF_PROJECT` / `IDF_PORT` 环境变量。
- 当前机器的 `<IDF_PATH>` 下**没有**这些脚本 → 直接用 §7 的 `idf.py`（先激活环境），或把原机器的 `idf_*.cmd` 拷过来、把里面的 `D:\esp-s31\...` 路径替换成 `<IDF_PATH>` / `<TOOLS_PATH>`。

---

## 8. COM 口

```powershell
[System.IO.Ports.SerialPort]::GetPortNames()                                                # 只列端口号
Get-PnpDevice -Class Ports | Where-Object Status -eq 'OK' | Select FriendlyName, InstanceId # 带设备名
```

- 认准设备名里的 `USB-SERIAL CH340K`、`CP210x`、`USB Serial Port`（原机器开发板即 `USB-SERIAL CH340K`，固定为 `COM23`）。
- 蓝牙虚拟串口（COM3~COM6 一类）与**未插入**的 CP210x / CH340 端口都不是开发板。
- 换端口：编辑 `.vscode\settings.json` 的 `"idf.portWin": "<COMx>"`。
- 报 `Could not open COMx, the port is busy... PermissionError(13, '拒绝访问。')` → 端口选错或被占用：关掉 SSCOM / 串口助手 / Putty / 残留的 `idf.py monitor` 窗口，重新插拔 USB，必要时重启 VS Code。

## 9. VS Code 配置

`.vscode\settings.json`：

```json
{
    "idf.currentSetup": "<IDF_PATH>",
    "idf.portWin": "<COMx>",
    "idf.cmakePath": "<TOOLS_PATH>\\tools\\cmake\\4.0.3\\bin\\cmake.exe",
    "idf.pythonInstallPath": "<TOOLS_PATH>\\python_env\\<PYENV>\\Scripts\\python.exe"
}
```

`.vscode\tasks.json` 任务清单（原机器已配好；当前工程目录里没有该文件）。全部任务统一调 `cmd /c <IDF_PATH>\idf_*.cmd`，因此不依赖终端类型：

| 任务 | 底层命令 | 说明 |
|---|---|---|
| `IDF: build` | `idf_build.cmd` | 增量编译，**Ctrl+Shift+B** 默认任务 |
| `IDF: build + flash` | `idf_build_flash.cmd <COMx>` | 日常最常用 |
| `IDF: flash` | `idf_flash.cmd <COMx>` | 只烧录（会先编译） |
| `IDF: monitor` | `idf.py -p <COMx> monitor` | 退出 Ctrl + ] |
| `IDF: menuconfig` / `IDF: size` / `IDF: fullclean` | 同名 `idf.py` 命令 | 配置 / 体积 / 清理 |

串口号来自输入变量 `comPort`（默认 `COM23`，运行时弹窗可改）。任务写法：

```json
{
    "label": "IDF: build",
    "type": "shell",
    "command": "cmd",
    "args": ["/c", "<IDF_PATH>\\idf_build.cmd"],
    "options": { "cwd": "${workspaceFolder}" },
    "problemMatcher": ["$espIdf", "$espIdfLd"],
    "group": { "kind": "build", "isDefault": true }
}
```

> **不要**写成 `"command": "…\\export.ps1 && idf.py build"`：VS Code 的 shell 任务在 Windows 上默认用 PowerShell，`&&` 只有 PowerShell 7+ 支持（5.1 直接语法错误），且 `idf.py` 会命中 `idf-exe` 启动器（见 §6.2）。确要用 PowerShell 任务就写 `& '<IDF_PATH>\export.ps1'; idf.py build`。

---

## 10. 排错速查

| 现象 | 处理 |
|---|---|
| `idf.py` 找不到命令 / 无法识别 | 环境未激活 → 执行 `<IDF_PATH>\export.ps1`，或用 §7.1 一键脚本 |
| `include could not find requested file: /tools/cmake/project.cmake` | `IDF_PATH` 未设置 → 激活环境（§11.1） |
| `CMake Error: The source directory does not appear to contain CMakeLists.txt` | 不在工程目录 → `cd <PROJECT>` |
| `Assembler messages: Fatal error: can't create ...: No such file or directory` | 路径含中文 → 挪到纯英文路径 |
| 构建系统冲突（NMake vs Ninja） | 删 `build` 后重编（§11.2） |
| 编译缓存异常、报错难懂 | `idf.py clean build`（或 `idf.py fullclean`） |
| `Could not open COMx … 拒绝访问` | 端口错 / 被占用 → §8 |
| 烧录失败 | 重新插拔 USB、关掉其它串口工具、必要时重启 VS Code |
| 烧录后串口无输出 | 确认串口选对（115200 8N1）、按一下板上 RESET |
| 日志中文乱码 | `PYTHONUTF8=1`（脚本已设）或 `chcp 65001` |
| 想改配置 / 看固件大小 | `idf.py menuconfig` / `idf.py size`（或对应 VS Code 任务） |

---

## 11. 两个高频报错详解

### 11.1 `include could not find requested file: /tools/cmake/project.cmake`

```
CMake Error at CMakeLists.txt:7 (include):
  include could not find requested file:
    /tools/cmake/project.cmake
```

**原因**：环境变量 `IDF_PATH` 未设置。`CMakeLists.txt` 用 `$ENV{IDF_PATH}` 定位 `/tools/cmake/project.cmake`，变量为空时路径被解析成 `/tools/cmake/project.cmake`（缺少 ESP-IDF 前缀）。

**处理**：执行 `<IDF_PATH>\export.ps1` 激活环境后重新编译；想一劳永逸见 §6.1。

### 11.2 构建系统冲突（NMake vs Ninja）

**现象**：报错与生成器（Generator）相关，例如找不到 `nmake.exe` 或 Ninja 相关错误。

**原因**：`idf.py` 默认用 Ninja；若此前用过别的构建系统（如 VS Code 插件自动配置的 NMake），`build` 目录里的 CMake 缓存记录了旧生成器，导致冲突。

**处理**：删除 `build` 目录让 CMake 重新配置：

```powershell
Remove-Item -Recurse -Force build     # CMD：rmdir /s /q build
idf.py build
```

---

> **最后更新**：2026-09-28（按"参数 / 概念 / 约束 / 激活 / 编译烧录 / COM / VS Code / 排错"重排并精简，去掉过程性叙述）
> **适用工程**：`factory_demo`（**ESP32_S31_RedHare5** / RedHare5 PCB）
> **ESP-IDF 版本**：v6.2.0（`sdkconfig` 基线，实测编译通过）
> 文档中的命令已在本机（`E:\esp-idf-masterV61UP` 环境）复核：`export.ps1` 激活 → `IDF_PATH=E:\esp-idf-masterV61UP\esp-idf-master`、`IDF_PYTHON_ENV_PATH=...\idf6.2_py3.10_env`、`idf.py --version` → `ESP-IDF v6.2.0`。
