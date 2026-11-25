# MP3 播放功能设计和问题解决说明

> 项目：**ESP32_S31_RedHare5** 工厂演示（factory_demo）
> 功能模块：读取 TF 卡中的 MP3 歌曲并播放
> 最后更新：2026-08-23

---

## 1. 总体功能说明

本工程在 **ESP32_S31_RedHare5** 开发板上实现了 **TF 卡 MP3 音乐播放器**，主要功能如下：

| 功能 | 说明 |
|------|------|
| **MP3 扫描** | 自动扫描 TF 卡根目录下所有 `.mp3` / `.MP3` 文件（最多 64 首） |
| **流式解码播放** | 使用 minimp3 软件解码，按 32KB 分块流式读取 TF 卡，边读边解码边播放 |
| **采样率自适应** | 按 MP3 文件实际采样率（44.1k/48k 等）自动配置 I2S 输出 |
| **歌曲列表 UI** | LVGL 界面显示歌曲列表、当前歌曲名、播放进度条、状态栏 |
| **播放控制** | 触摸屏点击歌曲播放、播放/暂停、上一曲/下一曲、音量滑条、返回 |
| **物理按键调音量** | vol+/vol- 按键在播放界面单击调节音量（±5） |
| **播放结束停止** | 一首歌播完自动停止，光标移到下一首，需手动点击播放 |
| **中文歌名支持** | FATFS UTF-8 编码读取 + FreeType 渲染中文字体 |

---

## 2. 系统设计说明

### 2.1 硬件平台

- **开发板**：ESP32_S31_RedHare5（赤兔五号，由乐鑫原厂 ESP32_S31_KORVO 二次开发，自研 RedHare5 PCB）
- **主控**：ESP32-S31（RISC-V 双核，320 MHz），16 MB Flash，16 MB PSRAM
- **音频**：ES8389 音频编解码芯片，I2S0 接口（TX/RX 共享端口）
- **存储**：TF 卡，通过 SDMMC 接口（4 位总线）挂载为 `/sdcard`
- **显示**：800×480 RGB LCD + GT1151 触摸屏，LVGL 9
- **输入**：4 个板载物理按键（ADC 检测），其中 vol+/vol- 用于音量

### 2.2 软件架构

```
┌─────────────────────────────────────────────────────────────────────┐
│                        factory_demo 主程序 (main.c)                  │
│  ┌──────────────────────────────────────────────────────────────┐   │
│  │               factory_music_player 模块                       │   │
│  │  ┌──────────┐  ┌─────────────┐  ┌─────────────────────────┐ │   │
│  │  │ 扫描器    │  │ 解码播放任务 │  │  LVGL 播放器界面         │ │   │
│  │  │(SD 扫描) │  │(music_task) │  │  (列表/进度/音量/按钮)    │ │   │
│  │  └──────────┘  └─────────────┘  └─────────────────────────┘ │   │
│  └───────────────┬──────────────────────────────┬──────────────┘   │
│                  │                              │                   │
│  ┌───────────────▼──────────────┐  ┌────────────▼───────────────┐  │
│  │   FATFS (esp_vfs_fat, UTF-8) │  │   esp_lvgl_adapter + LVGL 9│  │
│  └───────────────┬──────────────┘  └────────────┬───────────────┘  │
│                  │                              │ (FreeType 中文字体)│
│  ┌───────────────▼──────────────┐  ┌────────────▼───────────────┐  │
│  │   minimp3 (软件解码 MP3→PCM) │  │   800×480 RGB LCD + 触摸    │  │
│  └───────────────┬──────────────┘  └────────────────────────────┘  │
│                  ▼                                                 │
│  ┌──────────────────────────────────────────────────────────────┐  │
│  │  esp_codec_dev → I2S0 → ES8389 → 喇叭                        │  │
│  └──────────────────────────────────────────────────────────────┘  │
│                          ▲                                         │
│            物理按键 vol+/vol- (main.c 按键回调)                     │
└─────────────────────────────────────────────────────────────────────┘
```

### 2.3 关键设计决策

#### 2.3.1 流式读取解码（不整文件读入）
- **问题背景**：MP3 文件可达 11 MB，整文件读入 PSRAM 会 OOM。
- **设计**：固定 32 KB 读取缓冲（PSRAM），解码一帧消费一帧，数据不足时从 TF 卡补充，内存占用恒定。

#### 2.3.2 PSRAM 缓冲 64 字节对齐（SDMMC 直接 DMA）
- **问题背景**：未对齐的 PSRAM 缓冲无法被 SDMMC 直接 DMA，驱动需临时申请内部 RAM bounce buffer，内部 RAM 不足时读取失败（`allocate_dma_buf: not enough mem`）。
- **设计**：`alloc_aligned_psram()` 分配 PSRAM 并手动对齐到 64 字节（cache line），SDMMC 直接 DMA 到 PSRAM，无需内部 RAM。

#### 2.3.3 播放时独占 I2S 端口
- **问题背景**：mic（RX）和 speaker（TX）共享 I2S0。系统启动时 mic 以 48 kHz 占用端口，播放 44.1 kHz 报 `sample_rate conflict`。
- **设计**：播放第一帧解码后 `esp_codec_dev_close(mic)` + 按 MP3 采样率重开 speaker，独占 I2S；播放结束恢复 48 kHz mic+speaker。

#### 2.3.4 任务栈 24 KB（PSRAM）
- **问题背景**：`fopen/fread → VFS → FATFS → SDMMC` 调用链栈深，8 KB 栈溢出。
- **设计**：24 KB 任务栈放 PSRAM。**关键坑**：`xTaskCreateStatic` 的 `usStackDepth` 单位是 **words（×4）** 而非字节，需传 `MUSIC_TASK_STACK_WORDS`。

#### 2.3.5 内部 RAM 优化
内部 RAM（约 387 KB）被 LVGL 对象、camera、USB、WiFi 大量占用，导致 I2S DMA、FATFS 等关键分配失败。采取多层优化：
1. LVGL 显示缓冲 → PSRAM（`use_psram = true`）
2. LVGL 线程栈、ISP 管道任务栈 → PSRAM
3. 播放时暂停摄像头（释放任务栈 + esp_video 缓冲）
4. `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0`：普通 malloc（LVGL 对象等）优先 PSRAM
5. I2S DMA 缓冲从 6×240 减到 4×120 帧

#### 2.3.6 中文歌名支持
- **读取**：FATFS `CONFIG_FATFS_API_ENCODING_UTF_8=y`（磁盘 UTF-16 LFN 统一转 UTF-8）。
- **显示**：启用 FreeType，从 TF 卡加载中文字体（`/sdcard/NotoSansCJKsc-Regular.otf`），失败自动回退拉丁字体。三个关键点：
  1. **字体加载文件接口**：`CONFIG_LV_FREETYPE_USE_LVGL_PORT` 必须关闭，否则 FreeType 用 LVGL 文件系统（`lv_fs`，需 drive 前缀 `C:/`）打不开 VFS 路径 `/sdcard/...`；关闭后走标准 C `fopen`（VFS）。
  2. **LVGL 线程栈位置**：`ESP_LV_ADAPTER_DEFAULT_CONFIG` 的 `stack_in_psram` 默认 false，且 Kconfig 选项不会自动映射到 adapter 配置——BSP 必须**显式设置 `stack_in_psram = true`**，把 LVGL 线程栈放到 PSRAM。
  3. **LVGL 线程栈大小**：FreeType 渲染 CJK 字形栈需求大，16KB 会栈溢出，需加大到 **24KB**。

### 2.4 主要文件/模块说明

| 文件 | 职责 |
|------|------|
| `main/factory_music_player.c/h` | 播放器核心：扫描、解码播放任务、UI、音量、状态机 |
| `main/minimp3.h` | minimp3 单头文件 MP3 解码器（public domain） |
| `main/main.c` | 主程序：SD 挂载、按钮事件、界面刷新、摄像头管理 |
| `common_components/esp32_s31_korvo/esp32_s31_korvo.c` | BSP：音频 I2S 配置、显示配置、SD 卡挂载 |
| `sdkconfig.defaults` | 工程配置：PSRAM、FATFS UTF-8、FreeType、内存策略 |

---

## 3. 系统框图

```mermaid
graph TB
    subgraph SD["TF 卡 (SDMMC, /sdcard)"]
        MP3["MP3 歌曲文件"]
        FONT["中文字体 NotoSansCJKsc-Regular.otf"]
    end

    subgraph MCU["ESP32-S31 (RISC-V 双核)"]
        subgraph FS["FATFS (esp_vfs_fat, UTF-8)"]
            SCAN["扫描器: opendir/readdir 收集 .mp3"]
        end
        subgraph PLAYER["factory_music_player 解码播放任务 (core 1)"]
            STREAM["流式读取 32KB 缓冲 (PSRAM 64B 对齐)"]
            DEC["minimp3 解码 MP3→PCM"]
            CODEC["esp_codec_dev (采样率自适应)"]
        end
        subgraph UI["LVGL 9 + esp_lvgl_adapter"]
            LIST["歌曲列表"]
            SONG["当前歌曲名 (FreeType 中文字体)"]
            BAR["进度条 / 音量滑条 / 控制按钮"]
        end
        BTN["物理按键 vol+/vol-"]
    end

    AUDIO["ES8389 Codec → 喇叭"]
    DISP["800×480 RGB LCD + 触摸"]

    MP3 --> SCAN --> PLAYER
    MP3 --> STREAM --> DEC --> CODEC --> AUDIO
    FONT --> UI
    CODEC --> SONG
    PLAYER --> BAR
    BTN --> PLAYER
    LIST --> PLAYER
    UI --> DISP
```

---

## 4. 程序流程图

### 4.1 音乐播放器初始化流程

```mermaid
flowchart TD
    A["点击 'Music Player' 按钮"] --> B{"SD 卡已挂载?"}
    B -- 否 --> C["bsp_sdcard_mount() 挂载"]
    C --> B
    B -- 是 --> D["factory_audio_stop() 停止录音"]
    D --> E["factory_music_player_init()"]
    E --> E1["分配 24KB PSRAM 任务栈"]
    E --> E2["加载中文字体 (FreeType)"]
    E2 --> E3{"字体加载成功?"}
    E3 -- 是 --> E4["cn_font 生效"]
    E3 -- 否 --> E5["回退拉丁字体 (日志警告)"]
    E --> F["factory_music_player_scan() 扫描 MP3"]
    F --> G{"找到文件?"}
    G -- 否 --> H["提示 No MP3 found"]
    G -- 是 --> I["factory_camera_stop_preview() 暂停摄像头释放内存"]
    I --> J["factory_music_player_show() 显示播放器 UI"]
    J --> K["创建 100ms LVGL 刷新定时器"]
```

### 4.2 播放流程（music_player_task 主循环）

```mermaid
flowchart TD
    A["任务循环开始"] --> B{"state==PLAYING?"}
    B -- 否 --> B
    B -- 是 --> C["fopen(歌曲路径)"]
    C --> D["fread 读取 32KB 到 PSRAM 对齐缓冲"]
    D --> E["mp3dec_decode_frame 解码一帧"]
    E --> F{"samples>0 (有效帧)?"}
    F -- 否 --> G["buf_consume 跳过坏帧"] --> D
    F -- 是 --> H{"首次有效帧?"}
    H -- 是 --> I["esp_codec_dev_close(mic) + close(speaker)\nesp_codec_dev_open(speaker, MP3采样率)"]
    I --> J["esp_codec_dev_write 写 PCM"]
    H -- 否 --> J
    J --> K{"停止/暂停?"}
    K -- 暂停 --> P["等待恢复"]
    K -- 停止 --> L
    K -- 否 --> D
    L["fclose + 恢复 codec 48kHz (speaker+mic)"]
    L --> M{"正常播完?"}
    M -- 是 --> N["current_index 移到下一首, state=IDLE (停止)"]
    M -- 否(错误) --> O["state=ERROR"]
    M -- 否(用户停止) --> P2["state=IDLE"]
```

### 4.3 音量调节流程

```mermaid
flowchart TD
    A["物理按键 vol+ 或 vol- 单击"] --> B{"音乐播放器界面激活?"}
    B -- 否 --> C["忽略 (仅记录按键状态/LED)"]
    B -- 是 --> D["volume ± 5 (限制 0~100)"]
    D --> E["lv_slider_set_value 更新 UI 滑条"]
    E --> F["factory_music_player_set_volume()"]
    F --> G["esp_codec_dev_set_out_vol(speaker, volume)"]
    G --> H["日志: Music volume -> XX"]
```

### 4.4 返回主页面流程

```mermaid
flowchart TD
    A["点击 返回 (Back)"] --> B["factory_music_player_stop()"]
    B --> C["music_task: 停止解码, 恢复 codec 48kHz (speaker+mic)"]
    C --> D["删除 UI 刷新定时器"]
    D --> E["lv_disp_load_scr(factory_screen) 切回主界面"]
    E --> F["factory_ui_refresh_now() 检测 camera 停止"]
    F --> G["延迟 1 秒后 factory_camera_start_preview()"]
    G --> G1["camera task: bsp_camera_open() 重新完整初始化<br/>(新 fd / REQBUFS / mmap / QBUF)"]
    G1 --> G2["bsp_camera_start() + get_frame 渲染到 canvas"]
    G2 --> H["主界面恢复: 摄像头实时画面 / 录音 / 按键全部可用"]
```

## 5. 解决的问题汇总

### 5.1 问题总览

| # | 问题现象 | 根因 | 解决方案 | 涉及文件 |
|---|---------|------|---------|---------|
| 1 | 歌曲列表不显示歌名 | 列表容器高度写死 4px 内容被裁剪；UI 状态无定时刷新 | 高度改 `LV_PCT(100)`；新增 100ms LVGL 定时器刷新 UI | `factory_music_player.c` |
| 2 | 11.6MB 大文件 OOM | 整文件一次性读入 PSRAM | 改为 32KB 分块流式读取解码 | `factory_music_player.c` |
| 3 | `sdmmc_read_blocks failed (0x101)` 读 0 字节 | PSRAM 缓冲未 64B 对齐，SDMMC 需分配内部 RAM bounce buffer 失败 | 缓冲手动 64 字节对齐，SDMMC 直接 DMA 到 PSRAM | `factory_music_player.c` |
| 4 | `I2S sample_rate conflict 44100 vs 48000` | mic(speaker 共享 I2S0，mic 占用 48kHz | 播放时 close mic 独占 I2S，按 MP3 采样率配置，结束恢复 | `factory_music_player.c` |
| 5 | `stack overflow in task music_player` | **`xTaskCreateStatic` 栈深度单位是 words（×4）**，传字节数导致 FreeRTOS 认为栈 4 倍大，SP 落到堆中 | 传 `MUSIC_TASK_STACK_WORDS`（24576/4=6144），24KB 栈 | `factory_music_player.c` |
| 6 | `xQueueCreateMutex` abort（内部 RAM 耗尽） | 内部 RAM 仅剩几 KB | 显示缓冲/LVGL 栈/ISP 栈 → PSRAM；播放时暂停摄像头；`ALWAYSINTERNAL=0` | `sdkconfig`、BSP、`main.c` |
| 7 | 返回主页面死机（`Load access fault`） | 恢复 codec 的 I2S DMA 分配失败（内部 RAM 不足）与摄像头恢复并发竞争 | I2S DMA 缓冲 6×240→4×120；摄像头恢复延迟 1 秒 | BSP、`main.c` |
| 8 | 音量按键无反应 | 按键回调只处理状态/LED，未连接音量控制 | `BUTTON_SINGLE_CLICK` 处理 vol+/-，±5 并同步滑条 | `main.c` |
| 9 | 中文歌名乱码 | FATFS 代码页 437（ANSI/OEM），中文无法转码 | `CONFIG_FATFS_API_ENCODING_UTF_8=y` | `sdkconfig` |
| 10 | 中文歌名方块 □ | ①LVGL 无中文字体、FreeType 未启用；②`LV_FREETYPE_USE_LVGL_PORT` 使 FreeType 用 LVGL FS（需 `C:/` 前缀）打不开 `/sdcard/...`；③LVGL 栈在内部 RAM 且 16KB 不够（FreeType 渲染 CJK） | ①启用 FreeType，TF 卡加载中文字体；②**禁用 `LV_FREETYPE_USE_LVGL_PORT`**（走标准 C 文件接口）；③BSP 显式设 `stack_in_psram=true` + LVGL 栈 16KB→24KB | `sdkconfig`、`factory_music_player.c`、BSP、`main.c` |
| 11 | 播完自动连播 | 状态机播完设为 PLAYING | 改为 IDLE（播完停止，光标移到下一首） | `factory_music_player.c` |
| 12 | 按 Back 返回主页面后摄像头卡住不动 | 恢复时复用旧的 `bsp_camera` handle（STREAMOFF→STREAMON 不能完整重启传感器/DMA 管线，DQBUF 无帧）；`stop_preview` 不等待 task 退出导致 `start_preview` 被残留句柄拒绝 | ① task 退出时 `bsp_camera_close` + 置 NULL，下次恢复**重新 open 完整重建**；② `stop_preview` 不阻塞等待（避免 LVGL 线程死锁），恢复时靠 `state==IDLE` 检查兜底；③ 恢复增加诊断日志 | `factory_demo_camera.c`、`main.c` |
| 13 | 进入播放器时 LVGL 任务栈溢出 | `factory_camera_stop_preview` 在 LVGL 线程中 3 秒等待 camera task 退出，而 camera task 渲染需要 LVGL 锁 → 死锁；且 LVGL 栈在内部 RAM 仅 16KB，FreeType 渲染中文字形不够 | ①`stop_preview` 移除阻塞等待（只设标志）；②BSP 设 `stack_in_psram=true` 把 LVGL 栈移到 PSRAM；③LVGL 栈加大到 24KB | `factory_demo_camera.c`、BSP、`main.c` |

### 5.2 重点问题详细分析

#### 问题 5：任务栈溢出（words 单位 bug）—— 最隐蔽的根因

- **现象**：播放时 `***ERROR*** A stack overflow in task music_player has been detected`，且 8KB/24KB 栈修改后崩溃栈转储完全一致。
- **根因**：ESP-IDF FreeRTOS 中 `xTaskCreateStatic`/`xTaskCreateStaticPinnedToCore` 的 `usStackDepth` 参数单位是 **words**（`StackType_t` 元素个数，RISC-V 上 ×4 字节），而代码传入了字节数：
  ```c
  // 错误：24KB 被当作 24576 words = 96KB
  xTaskCreateStatic(..., MUSIC_TASK_STACK_BYTES, ...);
  // 正确：传 words
  xTaskCreateStatic(..., MUSIC_TASK_STACK_BYTES / sizeof(StackType_t), ...);
  ```
- **后果**：malloc 只分配 24KB，但 FreeRTOS 认为栈 96KB，任务 SP 从超出实际内存的位置开始运行，**直接写坏 PSRAM 堆**（覆盖 decoder/rdbuf/堆元数据），导致两次表现不同的崩溃（abort / stack overflow）。
- **证据**：`freertos_tasks_c_additions.h` 中 `pvPortMallocStack(usStackDepth * sizeof(StackType_t))`。

#### 问题 6+7：内部 RAM 严重不足

- **现象**：播放多首后内部 RAM 从 8KB 降到 83 字节，I2S DMA 分配失败 → `Load access fault` 死机。
- **根因**：内部 RAM（约 387KB）被大量普通 malloc（LVGL 界面对象等）占满，`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=16384` 让所有 <16KB 分配优先塞内部。
- **解决**（组合拳）：
  1. `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0`：普通 malloc 优先 PSRAM（LVGL 对象、FATFS、FreeType）
  2. LVGL 显示缓冲、LVGL 线程栈、ISP 管道任务栈 → PSRAM
  3. 播放时暂停摄像头、返回时延迟 1 秒恢复
  4. I2S DMA 缓冲 6×240 → 4×120（TX+RX 从 11.5KB 降到 3.8KB）

#### 问题 10：中文歌名显示

- **现象**：中文歌名先显示乱码（`ӳɽ��`），修正编码后变成方块 □。
- **解决**（三步）：
  1. **读取正确**：FATFS `CONFIG_FATFS_API_ENCODING_UTF_8=y`（`FF_LFN_UNICODE=2`），磁盘 UTF-16 LFN 统一转 UTF-8，日志中 `映山红.mp3` 等正常显示。
  2. **字体加载接口**：启用 FreeType（`CONFIG_ESP_LVGL_ADAPTER_ENABLE_FREETYPE=y` + `CONFIG_LV_USE_FREETYPE=y`）后仍显示方块——定位到 `LV_FREETYPE_USE_LVGL_PORT` 开启时，FreeType 用 LVGL 文件系统 `lv_fs_open()` 打开字体（`lv_ftsystem.c`），路径需 drive 前缀 `C:/...`，而代码传的是 VFS 路径 `/sdcard/...` → 打开失败 → `cn_font=NULL` → 回退拉丁字体。**禁用 `LV_FREETYPE_USE_LVGL_PORT`** 后 FreeType 走标准 C `fopen`（VFS），`/sdcard/NotoSansCJKsc-Regular.otf` 直接可用。同时 `music_load_cn_font` 增加文件存在性检查与明确日志（`CJK font file found` / `Loaded CJK font`）。
  3. **LVGL 渲染栈**：中文字体加载成功后 LVGL 任务栈溢出（见问题 13）——FreeType 渲染 CJK 字形需要更大栈，且栈必须在 PSRAM。
- **字体准备**：用户需自行下载中文字体（思源黑体/Noto Sans SC）复制到 TF 卡根目录并重命名为 `NotoSansCJKsc-Regular.otf`。

#### 问题 12：返回主页面后摄像头卡住

- **现象**：进入播放器（摄像头停止）再按 Back 返回，摄像头画面静止不动。
- **排查过程**：
  1. 通过诊断日志确认 `Camera restore: ret=ESP_OK, task=0x..., state=2` —— 恢复调用本身成功，task 已创建、`Camera stream started`。
  2. 但 `bsp_camera_get_frame`（`VIDIOC_DQBUF`）拿不到帧，画面无更新。
- **根因**（两个叠加）：
  1. **esp-video 流重启不彻底**：camera task 恢复时复用旧的 `bsp_camera` handle（代码 `if (!bsp_camera)` 跳过重新 open），只做 `STREAMOFF → STREAMON`。esp-video 的 STREAMOFF/STREAMON **不能完整重启传感器/DMA 管线**，导致 DQBUF 永久阻塞、无新帧。
  2. **`stop_preview` 不等待 task 退出**：若 camera task 未完全退出（`camera->task` 残留），`factory_camera_start_preview` 返回 `ESP_ERR_INVALID_STATE`，摄像头永不恢复。
- **解决**：
  1. camera task 退出（cleanup）时：`bsp_camera_stop()` → `bsp_camera_close()`（释放 mmap buffer + 关闭设备 fd）→ `camera->bsp_camera = NULL`。下次恢复时 `bsp_camera_open()` **完整重建**（重新打开设备 → REQBUFS → mmap → QBUF），传感器重新出帧。
  2. `factory_camera_stop_preview` **不阻塞等待** task 退出（只设 `stop_requested` 标志，避免在 LVGL 线程死锁，见问题 13）；恢复逻辑通过 `camera->state == IDLE` 检查 + 延迟确保 task 已退出。
  3. `main.c` 恢复逻辑打印诊断日志（`Camera restore: ret/task/state`）便于定位。
- **效果**：Back 返回主页面后摄像头画面恢复实时刷新。

#### 问题 13：进入播放器时 LVGL 任务栈溢出

- **现象**：`Camera task did not exit within 3s` 后 `Guru Meditation: Stack protection fault in task "lvgl"`，崩溃栈地址在内部 RAM（`0x2f06...`）。
- **根因**（两个叠加）：
  1. **死锁**：`factory_camera_stop_preview` 运行在 LVGL 线程（播放器按钮回调），其中加了 3 秒循环等待 camera task 退出；而 camera task 渲染帧需要 `bsp_display_lock`（LVGL 锁）→ LVGL 线程等 camera task、camera task 等 LVGL 锁 → **互相等待 3 秒**。
  2. **LVGL 栈不足且在内部 RAM**：`ESP_LV_ADAPTER_DEFAULT_CONFIG` 的 `stack_in_psram` 默认 **false**，且 `CONFIG_ESP_LVGL_ADAPTER_LVGL_THREAD_STACK_IN_PSRAM` Kconfig **不会自动映射**到 adapter 配置（BSP 未显式设置）→ LVGL 线程栈一直在内部 RAM；16KB 栈在 FreeType 渲染 CJK 字形时不够 → 栈溢出。
- **解决**：
  1. `factory_camera_stop_preview` 移除阻塞等待（只设标志，camera task 自行退出；恢复靠 `state==IDLE` 检查兜底）——解除死锁。
  2. BSP `bsp_display_start_with_config` 显式设置 `adapter_config.stack_in_psram = true` → LVGL 线程栈移到 PSRAM。
  3. `UI_DISPLAY_TASK_STACK_SIZE` 从 16KB 加大到 **24KB**（FreeType 渲染中文字形的栈需求）。
- **效果**：进入播放器/返回主页面均稳定，无栈溢出，中文歌名正常渲染。

---

## 6. 修改文件清单

| 文件 | 修改内容 |
|------|---------|
| `main/factory_music_player.c` | 新增（或重构）：流式读取、对齐缓冲、采样率适配、UI、音量、中文字体加载 |
| `main/factory_music_player.h` | 新增：播放器结构体、API、mic 句柄、cn_font 字段 |
| `main/minimp3.h` | 新增：minimp3 单头文件解码器 |
| `main/main.c` | 按键音量控制、摄像头暂停/延迟恢复（诊断日志）、LVGL 栈 16KB→24KB、音乐播放器接入 |
| `main/factory_demo_camera.c` | 停止时不阻塞等待（避免 LVGL 线程死锁）；退出时 `bsp_camera_close` + 置 NULL（恢复时完整重建相机管线） |
| `common_components/esp32_s31_korvo/esp32_s31_korvo.c` | 显示缓冲 PSRAM、I2S DMA 加深（6×240）、LVGL 线程栈 `stack_in_psram=true` |
| `sdkconfig` / `sdkconfig.defaults` | PSRAM 策略、FATFS UTF-8、FreeType（禁用 `LV_FREETYPE_USE_LVGL_PORT`）、任务栈 PSRAM |

---

## 7. 编译与测试

```bash
idf.py fullclean   # 重要：sdkconfig 变更必须全量重新配置
idf.py build
idf.py flash monitor
```

**TF 卡准备**：
1. 放入 MP3 文件（英文/中文名均可，中文名需 UTF-8 支持）
2. 如需中文显示，放入中文字体文件并重命名为 `NotoSansCJKsc-Regular.otf`（如思源黑体 `SourceHanSansSC-Regular.otf`）

**验证要点**：
- 日志出现 `Loaded CJK font from /sdcard/NotoSansCJKsc-Regular.otf`
- 中文歌名正常显示（非乱码/方块）
- 播放、切歌、音量按键、返回主页面均正常不死机
- `Free heap: internal=...` 保持足够余量（几十 KB 以上）

---
