# ESP32_S31_RedHare5 全功能验证固件（赤兔五号 / Red Hare 5）

![Red Hare 5 实机 · 工厂测试主页](factory_demo/images/red-hare-5-board.jpg)

> **开发板 / 整机全称：`ESP32_S31_RedHare5`**（赤兔五号，Red-Hare-5，自研 **RedHare5** PCB）。
> 本板由乐鑫原厂 **`ESP32_S31_KORVO`** 开发板 **二次开发** 而来；本工程源自官方 `espressif/esp-dev-kits` →
> `examples/esp32-s31-korvo` 的 `factory_demo`，叠加本板硬件定义后，用于**出厂全功能验证 + 功能扩展**。
>
> | 维度 | 一句话结论 |
> |---|---|
> | 仓库构成 | `factory_demo/`（可编译工程：出厂测试 UI + 功能模块）＋ `common_components/`（BSP + GT911 触摸驱动） |
> | 分支 | `main` = GT1151Q 屏全功能正常版（基线）｜`gt911-port` = 一块固件兼容两种屏（**当前实验基线**，2026-09-27 实测通过） |
> | 功能 | 出厂演示原生 9 项 ＋ 本工程扩展 4 项（MP3 播放 / 无线连接测试 / USB 摄像头 / 中文字体）→ **第二节** |
> | 硬件差异 | 屏接口形式、RGB 引脚与时序、摄像头安装角度 → **第三节**（详版见 `factory_demo/RedHare5与ESP32_S31_KORVO硬件和驱动设计差异说明0928.md`） |

**目录**

| 章节 | 内容 |
|---|---|
| [一、项目概览](#一项目概览) | 板卡身份、仓库结构、版本与分支 |
| [二、功能汇总（详细列表）](#二功能汇总详细列表) | 功能总表 + 各功能详解 + UI 布局 + 资源统筹 |
| [三、硬件平台与板级差异](#三硬件平台与板级差异) | 与官方 BSP 的差异、软件适配点、代码位置 |
| [四、编译 / 烧录 / 上电自检](#四编译--烧录--上电自检) | 环境、命令、关键配置、自检日志 |
| [五、实验记录与文档索引](#五实验记录与文档索引) | 各功能详细记录文档 |
| [六、已知问题与下一步](#六已知问题与下一步) | 音频音量结论、GT911 注意事项、实验方向 |
| [七、协作纪律](#七协作纪律) | 备份、验证、回滚要求 |
| [八、实拍素材与视频](#八实拍素材与视频) | 整机 / PCB / 摄像头 / 触摸操作 / 小智对话画面实拍 + 两段实机视频 |

---

## 一、项目概览

### 1.1 板卡与工程身份

| 项目 | 内容 |
|---|---|
| 开发板 / 整机 | **ESP32_S31_RedHare5**（赤兔五号 / Red-Hare-5） |
| 二次开发来源 | 乐鑫原厂 **ESP32_S31_KORVO** 开发板（官方 BSP 与示例） |
| PCB | 自研 **RedHare5**（早期文档称 Chitu-5）；屏幕引脚 / 时序与原厂 BSP 默认假设**不同** |
| 主控 | ESP32-S31（RISC-V 双核 320 MHz）＋ 16 MB Flash ＋ 16 MB Octal PSRAM 250 MHz |
| 无线能力 | Wi-Fi 6（802.11ax）/ BLE 5.4 / IEEE 802.15.4（Zigbee、Thread 射频） |
| 显示屏 | 4.3" 800×480 RGB（慧勤 WKS43WV048-WCT，GT1151Q 触摸），**兼容正点原子 GT911 模块** |
| 代码入口 | `factory_demo/main/main.c`（UI 与流程）＋ 各功能模块 ＋ `factory_demo/ui/`（SquareLine 导出界面） |
| 目标芯片 | `idf.py --preview set-target esp32s31`（ESP-IDF ≥ 6.1.0，实测 v6.2） |

![Red Hare 5 整机 3/4 视角](factory_demo/images/red-hare-5-whole.jpg)

*图 1-1　整机实拍：4.3" 800×480 RGB 屏压在自研 **RedHare5** PCB 上；右上为可调角度的摄像头支架（FPC 引出），右侧为喇叭（J13 / J15 座）。*

### 1.2 仓库结构

| 路径 | 内容 |
|---|---|
| `factory_demo/` | 可编译工程根：`CMakeLists.txt`、`sdkconfig.defaults`、`partitions.csv`、`main/`、`ui/`、`managed_components/` |
| `factory_demo/main/` | 出厂测试主程序与全部功能模块（与 2.1「实现文件」列一一对应） |
| `factory_demo/ui/` | SquareLine Studio 导出的咖啡机演示 UI（`ui.c`、`screens/`、`images/`、字体与主题管理器） |
| `common_components/esp32_s31_korvo/` | 板级支持包 BSP：显示 / 触摸 / 音频 / 按键 / 指示灯 / SD / 摄像头；本板硬件定义已写回（第三节） |
| `common_components/esp_lcd_touch_gt911/` | 本地 GT911 触摸驱动（地址探测 + 复位时序 + 只读配置校验） |
| `capture_touch3.py` | 串口日志抓取脚本（配合留档，见 4.1） |
| 文档 | 本 `README.md`（总览与功能汇总）＋ `factory_demo/*.md`（各功能详解，见第五节） |

### 1.3 版本与分支

| 分支 | 状态 | 说明 |
|---|---|---|
| `main` | GT1151Q 屏「全功能正常」版（基线） | 显示 + GT1151Q 触摸 + 音频 + TF 卡音乐 + 摄像头，实机全部正常 |
| `gt911-port` | **当前实验基线（后续所有实验的起点）** | 在 `main` 之上**只加**「一块固件兼容两种触摸屏」；音频 / 摄像头 / TF 卡逻辑保持厂商实现不变 |

> `main` 的源码来源：早期只保留了整包 bin、没有源码备份，当前源码是**重新拼回**的 ——
> 官方 BSP 与示例（`main/`、`ui/`、`assets/`）已逐字节还原核对（0 差异），再叠加本板硬件定义（第三节）
> 与「LVGL 绘制缓冲放 PSRAM」两处修正；编译烧录后与 bin 行为一致（自检日志见 4.4）。

---

## 二、功能汇总（详细列表）

状态口径：**官方功能** = 出厂演示原生、本次未改逻辑；**实机通过** = 已在 RedHare5 实机验证（含串口日志留档）。

### 2.1 功能总表（一屏看全）

| # | 功能 | 状态 | 界面入口 / 表现 | 实现文件（`factory_demo/main/`） | 详见 |
|---|---|---|---|---|---|
| 1 | 显示屏（RGB 800×480） | 实机通过 | 全部界面 | BSP `esp32_s31_korvo.c` + `include/bsp/display.h` | 2.2 / 3.2 / 3.3 |
| 2 | 触摸（两种屏自动识别） | 实机通过 | 全屏可触 | BSP + `common_components/esp_lcd_touch_gt911/` | 2.2 / 3.4 |
| 3 | 咖啡机 LVGL 演示 | 官方功能 | Header `Coffee` 按钮 | `ui/ui.c`、`coffee_assets.c` | 2.2 |
| 4 | DVP 摄像头预览 | 官方功能 | Camera 卡片左画布 `DVP 240` | `factory_demo_camera.c` | 2.2 |
| 5 | 摄像头 ISP 寄存器 dump | 官方功能 | Camera 卡片右上 `ISP` 按钮 | `factory_demo_isp_dump.c` | 2.2 |
| 6 | 音频录音 / 回放 | 官方功能 | Audio Test 卡片 `Record` 按钮 | `factory_demo_audio.c` | 2.2 / 六 |
| 7 | 4 按键 + WS2812 指示灯 | 官方功能 | Buttons / LED 卡片 | `main.c` + BSP `led.c` / `button.h` | 2.2 |
| 8 | USB HID（USB 主机） | 官方功能 | USB HID 卡片 | `factory_demo_usb_hid.c` | 2.2 |
| 9 | TF 卡（SDMMC 4-bit） | 官方功能 | Storage 卡片 | `main.c` + BSP `sdcard.h` | 2.2 |
| 10 | **MP3 播放器** | 实机通过 | Storage 卡片 `Music` 按钮 | `factory_music_player.c` + `minimp3.h` | 2.3 |
| 11 | **无线连接测试**（Wi-Fi 6 / BLE 5.4 / Zigbee / Thread） | 实机通过 | Header 4 个协议按钮 | `factory_demo_net.c` | 2.3 / 2.5 |
| 12 | **USB 摄像头（UVC）** | 实机通过 | Camera 卡片右画布 `USB cam` | `factory_demo_uvc.c` | 2.3 |
| 13 | 中文字体（FreeType CJK） | 实机通过 | MP3 歌名、中文界面 | `main.c` + `ui/` + TF 卡字体文件 | 2.3 |

---

### 2.2 出厂演示原生功能（逐项详解）

#### （1）显示屏 —— RGB 800×480，软硬件关键参数

| 项目 | 值 |
|---|---|
| 分辨率 / 像素格式 | 800×480 / RGB565 |
| 像素时钟 / 场频 | **33 MHz** / 约 64 Hz（行场总计 976×528，详见 3.3） |
| 帧缓冲 | `fb_count = 3` |
| 撕裂规避 | `ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL`（三重局部缓冲） |
| 绘制缓冲 | 3 × 800 × 160 × 2 ≈ 750 KB，**必须放 PSRAM**（见 3.6） |
| PPA 硬件加速 | 开启（`enable_ppa_accel = true`） |
| LVGL 任务栈 | 24 KB（FreeType 渲染 CJK 字形需要额外余量） |
| 其他 LVGL 配置 | 刷新周期 15 ms、`LV_DPI_DEF=60`、图片头缓存 32、`LV_CACHE_DEF_SIZE=4 MB` |

#### （2）触摸 —— I2C0 轮询，双芯片自动识别

- 总线：I2C0（SDA=GPIO0、SCL=GPIO1），100 kHz；与 ES8389、摄像头 SCCB 共用。
- 开机读 `0x8140` 产品 ID：`1158` → GT1151Q（官方 `esp_lcd_touch_gt1151`）；`911` → GT911（本地驱动）；
  探测地址 `0x14` / `0x5D` 两个都试，**无需手动改配置**（机制与关键事实见 3.4）。
- 上报方式：轮询（polled），坐标范围 800×480。

#### （3）咖啡机 LVGL 演示（官方 UI）

- 由 SquareLine Studio 导出（`ui/project.info`：SquareLine 1.5.4，导出时间 2026-05-06），入口 = Header `Coffee` 按钮。
- 图片素材打包进 **`coffee_pjpg` 分区**（6 MB @ `0x810000`），由 `esp_mmap_assets` 通过 `coffee_assets_init()` 加载。
- 演示页内置返回按钮，可返回工厂测试主页（`factory_add_coffee_back_buttons()`）。

![实机触摸操作 · 咖啡机演示页](factory_demo/images/正面操作照片.jpg)

*图 2-1　触摸操作实拍：屏上运行 SquareLine 咖啡机演示（`Customize` 页），手指点按即响应 —— 触摸由 GT1151Q / GT911 自动识别后驱动（见 3.4）。*

#### （4）DVP 摄像头预览（官方功能）

| 项目 | 说明 |
|---|---|
| 传感器 | OV3660（`CONFIG_CAMERA_OV3660=y`） |
| 输出格式 | RGB565_BE，**240×240 @ 24 fps**（`CONFIG_CAMERA_OV3660_DVP_RGB565_BE_240X240_24FPS=y`） |
| 接口 | DVP 并口 + SCCB（共用 I2C0，地址 `0x3C`）；本次仅**机械安装角度**改进，电气与固件功能未改 |
| 显示 | 通过 LVGL 画布 240×240 渲染在 Camera 卡片左侧，角标 `DVP 240`（非 240×240 配置时为 `DVP 640`） |
| 缩放 | PPA 硬件缩放（`ppa_srm`），避免 CPU 拷贝 |
| 启动 | 在 LVGL 之前初始化（先用共享 I2C），等待首帧最多 3 s（`UI_CAMERA_FIRST_FRAME_TIMEOUT_MS`） |
| 协作 | 进入无线测试屏时暂停预览释放内部 RAM，退出后恢复（见 2.5） |

![摄像头安装角度改进](factory_demo/images/red-hare-5-camera-angle.jpg)

*图 2-2　摄像头安装角度改进：OV3660 传感器经 FPC 引到**可调角度支架**上（电气接口与固件未改，见 3.5）。*

#### （5）摄像头 ISP 寄存器 dump（官方功能）

- Camera 卡片右上角 `ISP` 按钮（62×26），点击后把 sensor 的 ISP 寄存器块打印到串口日志，
  便于排查画质 / 寄存器问题（实现：`factory_demo_isp_dump.c`）。

#### （6）音频录音 / 回放（官方功能，ES8389）

| 项目 | 说明 |
|---|---|
| 链路 | ES8389（I2C0 地址 `0x10`）＋ 2×NS4150 功放；喇叭座 J13 / J15 |
| I2S 引脚 | MCLK=GPIO2、SCLK=GPIO3、LRCLK=GPIO4、SDOUT=GPIO5、DSIN=GPIO6 |
| 功放使能 | `PA_CTRL = GPIO7`（高有效） |
| 界面 | Audio Test 卡片：进度条 + `Record` 按钮（按一次录音，再按回放，按钮文字随状态变化）+ 状态文本 |
| 状态机 | `IDLE / RECORDING / PLAYING / ERROR`；录音写入 PSRAM 缓冲，回放结束后停止 |
| 默认采样率 | 48000 Hz（音乐播放按歌曲实际采样率另行重配 I2S） |
| 默认音量 | **厂商默认 55**（≈ −20 dB）；「声音偏小」的处理口径见 **第六节**（不要动 ES8389 模拟输出电平） |

#### （7）4 按键 + WS2812 指示灯（官方功能）

| 按键 | UI 名称 | 指示灯颜色 | RGB（低亮度） |
|---|---|---|---|
| `BSP_BUTTON_SET` | `set` | Amber | 28 / 18 / 4 |
| `BSP_BUTTON_MODE` | `mode` | Blue | 6 / 14 / 28 |
| `BSP_BUTTON_VOLDOWN` | `vol-` | Green | 4 / 28 / 10 |
| `BSP_BUTTON_VOLUP` | `vol+` | Red | 28 / 4 / 4 |

- 按键事件 → 点亮对应灯，同时在 Buttons / LED 卡片高亮该键并显示状态文本（如 `set / pressed`）。
- 在 MP3 播放界面下，`vol+` / `vol-` 物理按键直接调节播放音量。

#### （8）USB HID（USB 主机，官方功能）

- 依赖 `usb_host_hid ^1.0.1`；开启 HUB 支持（`CONFIG_USB_HOST_HUBS_SUPPORTED=y`、`USB_HOST_HUB_MULTI_LEVEL=y`）。
- 状态机 `IDLE / WAITING / CONNECTED / DISCONNECTED / ERROR`；卡片显示连接/断开计数、鼠标坐标与左右键、最后一条输入。
- **初始化失败优雅降级**，不阻塞启动；它同时负责**安装 USB Host**（在 `app_main()` 最先执行，保证有足够内部 RAM 分配 4 KB 控制传输缓冲），UVC 通过 `factory_usb_hid_wait_usb_host_ready()` 与之同步。

#### （9）TF 卡（SDMMC 4-bit，官方功能）

| 项目 | 说明 |
|---|---|
| 引脚 | CLK=GPIO24、CMD=GPIO25、D0..D3=GPIO20..23、卡座控制=GPIO39 |
| 挂载 | 失败重试 2 次（间隔 100 ms）；挂载成功后**写探测文件**验证读写 |
| 界面 | Storage 卡片显示状态（`Not checked` / 挂载结果等） |
| 依赖它的功能 | MP3 播放（扫歌）、中文歌名（字体文件放卡根目录） |

---

### 2.3 本工程扩展功能（逐项详解）

#### （10）MP3 播放器（2026-08-23 新增）

| 项目 | 说明 |
|---|---|
| 入口 | 主页 Storage 卡片 `Music` 按钮（`factory_music_player_show()`） |
| 扫描 | TF 卡根目录 `/sdcard` 下所有 `.mp3` / `.MP3`，最多 64 首（`MP3_MAX_FILES`），单文件名最长 128 |
| 解码 | **minimp3 软件解码**（`minimp3.h`），32 KB 分块流式读取，边读边解码边播放 |
| 采样率 | 按当前歌曲**实际采样率自动重配 I2S**（日志示例 `Speaker configured: 44100 Hz, 2 ch`） |
| 资源 | 播放任务栈静态分配（`StaticTask_t`）；播放期间**独占 I2S 输出**并自动暂停录音 |
| 触摸交互 | 列表点歌、播放/暂停、上一曲/下一曲、音量滑条、播放进度条、返回主页 |
| 物理按键 | 播放界面下 `vol+` / `vol-` 调节音量 |
| 中文歌名 | FreeType 渲染，字体 `NotoSansCJKsc-Regular.otf` 需放在 **TF 卡根目录**（`LV_FREETYPE_USE_LVGL_PORT` 必须保持**关闭**，否则 `/sdcard/...` 路径打不开） |
| 返回主页 | 退出后**延迟**恢复摄像头（先等播放器归还 I2S DMA，再让摄像头申请内部 RAM，避免竞争） |
| 详解 | [`mp3播放功能设计和问题解决说明.md`](factory_demo/mp3播放功能设计和问题解决说明.md) |

#### （11）无线连接测试（2026-08-24 新增）

每个协议按钮进入一张全屏 **「配网 + 功能测试」UI**：测试项清单（`PASS / FAIL / RUN / WARN / N/A`）＋ 运行日志 ＋
配网信息卡片 ＋ `Start Test / Provisioning / Stop / Back` 操作按钮（2×2 布局）。

| 按钮 | 测试内容 | 配网方式 |
|---|---|---|
| `wifi6` | STA 驱动初始化 → 2.4G 扫描 → 802.11ax(HE) 邻居探测 → 连接 AP → RSSI → DHCP | SoftAP `RedHare5-WiFi6` / 密码 `12345678`，或经 BLE 配网写入 |
| `BLE5.4` | NimBLE 协议栈 → 广播 `RedHare5-BLE54` → GATT 服务 `0xFFE0`/`0xFFE1` → 连接 → 2M PHY / DLE | 手机经 GATT 特征写入 `[ssid_len][ssid][pwd_len][pwd]`，存 NVS |
| `Zigbee` | 802.15.4 射频：初始化 → PAN `0x5A31` / ch15 → ED 能量检测 → TX/RX 测试帧 | 开射频接收等待对端 |
| `Thread` | 同 802.15.4 **射频级**测试 | 同 Zigbee；完整 Thread 1.4 组网需 OpenThread |

> Zigbee / Thread 当前为**射频级验证**（真实收发）；协议栈级组网（esp-zigbee-sdk / OpenThread）为后续扩展项。
> 测试规划、编译配置与完整调试记录见 [`无线连接功能测试规划.md`](factory_demo/无线连接功能测试规划.md)。

#### （12）USB 摄像头 UVC 预览（2026-08-27 新增）

| 项目 | 说明 |
|---|---|
| 入口 / 表现 | 主页 Camera 卡片**右侧 240×240 画布**（角标 `USB cam`）；未接入时显示占位文本 `Waiting for USB camera...`，首帧到达自动切为实时图像 |
| 驱动链路 | `espressif/usb_host_uvc ^2.5.0`（复用 USB HID 安装的 USB Host 与事件循环）→ 设备枚举 → 流选择 → 开流 → 收帧 |
| 优选格式 | **MJPEG 640×480**（Full-Speed USB 下 YUY2 高分辨率会超带宽） |
| 软件解码 | MJPEG 经 `esp_new_jpeg` 软解为 RGB565（16 字节对齐 PSRAM 缓冲）；居中裁剪 + 最近邻缩放到 240×240；YUY2 直接做色空间转换 |
| 内存 | 帧缓冲 / 解码缓冲 / 画布缓冲**全部放 PSRAM**；任务栈也走 PSRAM（`CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`） |
| 释放 | `factory_uvc_deinit()` 彻底清理队列 / 信号量 / 互斥锁，退出时 `uvc_host_uninstall()` 并释放解码缓冲 |
| 热插拔 | 断开自动停流回到等待态，重新插入自动恢复预览 |
| 使用 | 把 UVC 免驱摄像头（如 OV5640 / OV2640 转接板）插入板载 **USB Host** 口，上电即预览；标签显示 `USB: OK WxH` |
| 详解 | [`USB摄像头功能集成与调试记录.md`](factory_demo/USB摄像头功能集成与调试记录.md) |

#### （13）中文字体支持（FreeType CJK）

- `CONFIG_ESP_LVGL_ADAPTER_ENABLE_FREETYPE=y` + `CONFIG_LV_USE_FREETYPE=y`，字形缓存 256。
- 字体文件 `NotoSansCJKsc-Regular.otf` 放 **TF 卡根目录**，用于 MP3 中文歌名与中文界面文本。
- 注意：`LV_FREETYPE_USE_LVGL_PORT` 必须保持关闭（用标准 C 文件 API 打开 `/sdcard/...`）。

---

### 2.4 主界面布局（工厂测试页）

Header 卡片（24,20，752×72）标题 `Red Hare 5`、副标题 `LCD/Camera/Audio/SD`，右侧 5 个按钮：

| 按钮 | 功能 |
|---|---|
| `wifi6` | Wi-Fi 6 配网 + 功能测试（见 2.3 第 11 条） |
| `BLE5.4` | BLE 5.4 广播 + GATT 配网测试 |
| `Zigbee` | 802.15.4 射频级测试 |
| `Thread` | 802.15.4 射频级测试 |
| `Coffee` | 原咖啡机 LVGL 演示（全屏） |

其余卡片：

| 位置 | 卡片 | 内容 |
|---|---|---|
| 左（24,110，500×258） | Camera | 左画布 `DVP 240`（板载 DVP）＋ 右画布 `USB cam`（UVC）＋ 右上 `ISP` dump 按钮 |
| 右列（524,110，252×160） | Audio Test | 进度条 + `Record` 按钮 + 状态文本 |
| 右列（524,286，252×82） | Storage | TF 卡状态 + `Music` 按钮（进 MP3 播放器） |
| 底部左（24,382，486×92） | Buttons / LED | 4 个按键灯（`set` / `mode` / `vol-` / `vol+`）+ 状态文本 |
| 底部右（526,382，250×92） | USB HID | USB 主机状态 + 最后输入 |

整体深色主题（背景 `#071222`、卡片圆角 22），UI 每 **100 ms** 刷新一次（`UI_REFRESH_PERIOD_MS`）。

---

### 2.5 资源统筹（跨功能的关键约束）

本板**内部 SRAM 仅 512 KB**，而射频栈要与摄像头 / 音频 / USB / LVGL 竞争内部 RAM，因此有下列硬约束：

| 约束点 | 措施 |
|---|---|
| 射频栈互斥 | 启动 BLE / 802.15.4 前先 `esp_wifi_deinit()` 释放 Wi-Fi 驱动约 40 KB 内部 RAM |
| Wi-Fi 静态缓冲压到最小 | `STATIC_RX_BUFFER_NUM=2`、`STATIC_TX_BUFFER_NUM=1`、`CACHE_TX_BUFFER_NUM=0`、`IRAM_OPT=n`、`RX_IRAM_OPT=n`（内部堆约 308 KB） |
| NimBLE 放 PSRAM | `CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y`；关闭 central / observer / GATT client，仅 1 连接 |
| 音频 I2S | **硬件不支持重建**，故编码器永不删除/重建；进无线测试前释放、退出后重建并由 `factory_net_audio_reinit_pending()` 通知调用方刷新句柄 |
| 音乐播放器 | 不重建（避免 FreeType 二次创建崩溃） |
| 摄像头 | 进无线测试屏暂停预览释放内部 RAM，退出恢复 |
| 普通 `malloc()` | `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0`（优先 PSRAM）、`SPIRAM_MALLOC_RESERVE_INTERNAL=12768`；LVGL 线程栈放 PSRAM |
| USB | USB Host 在 `app_main()` **最先前**初始化（此时内部 RAM 最充足），失败优雅降级 |
| BSS / noinit 段 | `SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`、`SPIRAM_ALLOW_NOINIT_SEG_EXTERNAL_MEMORY=y` |

---

## 三、硬件平台与板级差异

原厂方案指 **ESP32_S31_KORVO** 开发板。相对原厂，本板有三处硬件改动：**屏幕（电气 + 机械）**、
**摄像头安装角度（机械）**、**屏接口由 40P FPC 改为树莓派 40P 扩展接口**；差异已写回 BSP。

> 详版（含原始设计说明）见 [`factory_demo/RedHare5与ESP32_S31_KORVO硬件和驱动设计差异说明0928.md`](factory_demo/RedHare5与ESP32_S31_KORVO硬件和驱动设计差异说明0928.md)，以下为工程使用所需的全部关键结论。

![RedHare5 PCB 背面丝印：板名与 树莓派 40P ↔ LCD-spi 引脚对照表](factory_demo/images/red-hare-5-pcb.jpg)

*图 3-1　PCB 背面丝印：板名 **赤兔五号 V01 / Red Hare 5**、**ESP32-S31 AIoT 模块化科创平台**；右侧丝印即 **Raspberry Pi 40P ↔ LCD-spi** 引脚对照表，学生接线可直接照此核对。*

![RedHare5 PCB 正面：树莓派 40P 扩展接口 / LCD RGB / TF 卡 / 摄像头 FPC](factory_demo/images/red-hare-5-pinout.jpg)

*图 3-2　PCB 正面：左侧为 **树莓派 40P 扩展接口**（原厂 40P FPC 屏座改到此处），丝印标出 `Raspberry Pi` 与 `LCD RGB`；同图可见 TF 卡座、摄像头 FPC 座、USB2.0 HOST、按键与 MIC / 喇叭座。*

### 3.1 屏接口形式

| 项目 | 原厂 ESP32_S31_KORVO | **ESP32_S31_RedHare5（本设计）** |
|---|---|---|
| 屏接口 | 40P FPC 排线座 | **树莓派 40P 扩展接口** |
| 屏模组 | 官方配套屏 | 4.3" 800×480 RGB（慧勤 WKS43WV048-WCT，GT1151Q），**兼容正点原子 GT911 模块** |

### 3.2 RGB 引脚映射与屏控制脚（两版**完全不同**）

| 信号 | 原厂 BSP 定义 | **RedHare5（已采用）** |
|---|---|---|
| RGB DATA0..DATA4 | GPIO 8, 9, 10, 11, 12 | **GPIO 19, 33, 34, 35, 36** |
| RGB DATA5..DATA10 | GPIO 13, 14, 15, 16, 17, 18 | GPIO 13, 14, 15, 16, 17, 18（相同） |
| RGB DATA11..DATA15 | GPIO 19, 33, 34, 35, 36 | **GPIO 8, 9, 10, 11, 12** |
| PCLK / DE / HSYNC / VSYNC | GPIO 40 / 43 / 44 / 45 | GPIO 40 / 43 / 44 / 45（相同） |
| `BSP_LCD_BACKLIGHT` | `GPIO_NUM_NC`（不驱动） | **GPIO38，高有效**（不打开则串口称初始化成功、屏幕全黑） |
| `BSP_LCD_CS / MOSI / SCK` | 38 / 60 / 61 | **NC**（该屏纯 RGB，无 SPI 命令通道；这三脚本设计另作他用） |
| `BSP_LCD_DISP_EN` | NC | NC（不使用） |
| `BSP_LCD_TOUCH_RST / INT` | NC / NC | **GPIO61 / GPIO60**（触摸与 ES8389、摄像头 SCCB 共用 I2C0：SDA=GPIO0，SCL=GPIO1；**GPIO61 同时是 BOOT 键与 esptool 的 RTS 下载脚**，见下方说明） |
| `BSP_CAMERA_GM_FK` | GPIO 38 | **NC**（GPIO38 已改作屏背光） |

> 说明：**低 5 位（B）与高 5 位（R）对调**。沿用原厂定义会出现「屏不亮 / 颜色错乱」，本设计已按上表在 BSP 中修正。
>
> **GPIO61 一脚本三角色（务必记住）**：它既是 GT911 的 RST，又是 **BOOT 键**，还是 **esptool 经 RTS 拉的自动下载脚**。
> 复位脉冲结束后固件把它**交还为浮空输入**（`[LOCAL PATCH 2026-09-30]`，见 3.6），RST 由模组自带的上拉保持非有效；
> 若把它留在「推挽输出高」，就会顶住 BOOT 键与烧录器，表现为偶发 `No serial data received`（烧不进 / 上电被拖住）。
> 副作用：按 BOOT 键（或烧录器拉 RTS）会让 GT911 复位一次，触摸短暂重初始化。

### 3.3 面板时序

| 参数 | 原厂 | **RedHare5（33 MHz）** |
|---|---|---|
| 像素时钟 PCLK | 26 MHz | **33 MHz** |
| HSYNC 脉宽 / 后沿 / 前沿 | 1 / 40 / 20 | **48 / 88 / 40** |
| VSYNC 脉宽 / 后沿 / 前沿 | 1 / 10 / 5 | **3 / 32 / 13** |
| 行场总计 / 刷新 | — | 976 × 528，约 64 Hz |

（33 MHz 与上表消隐参数取自该屏模组厂商参考程序，实机显示正常。）

### 3.4 触摸控制器（一块固件兼容两种屏）

| 项目 | GT1151Q 屏（本机标配） | GT911 模块（兼容） |
|---|---|---|
| 芯片标识（`0x8140`） | `1158` | `911` |
| I2C 地址 | `0x14` | `0x14` 或 `0x5D`（**由上电瞬间 INT 电平决定**：低 → `0x5D`，高 → `0x14`） |
| 驱动 | 官方 `esp_lcd_touch_gt1151` | 本地 `esp_lcd_touch_gt911`（地址探测 + 复位时序 + 只读配置校验） |

BSP 开机先读 `0x8140`，自动切换到对应驱动，**无需手动改配置**；两地址都会探测。

**GT911 关键事实（务必记住）**

| 项目 | 值 |
|---|---|
| 芯片 | GT911（`CTP ID:911 patch 601020 mask 03E001 sensor 0x00`） |
| I2C 地址 | 由上电瞬间 INT 电平决定：INT 低 → `0x5D`，INT 高 → `0x14`；两种都出现过，两个都必须试 |
| 配置表 | 芯片 NVM 自带的表（实测 `ver 0x65 / 800×480 / 5 点 / checksum 0xC5` 自洽）即可工作，**无需写表** |
| 实测证据 | 30 s 只读窗口：**558 次轮询 / 507 次报点 / 0 次失败**，坐标随手指移动 |
| 早期「引擎在跑但 0 报点」 | 配置区被清空/写坏 + 一直在 `0x14` 上找它；模块本身没问题 |
| **纪律** | **不要往 GT911 的 NVM 写表**（会覆盖出厂配置，已丢过一次）；`TEMP_GT911_*` 默认全关；写 NVM 前必须先完整读取并保存 184 字节配置表，详见第六节 |

### 3.5 未改动子系统（确认清单）

| 子系统 | 说明 |
|---|---|
| 摄像头 | 电气接口**不变**（DVP 并口 + SCCB，共用 I2C0，`0x3C`）；仅**机械上改进安装角度**；固件**未做功能修改** |
| 音频 | ES8389（I2C0 地址 `0x10`）＋ 2×NS4150 功放；I2S：MCLK=GPIO2、SCLK=GPIO3、LRCLK=GPIO4、SDOUT=GPIO5、DSIN=GPIO6；PA_CTRL=**GPIO7**（高有效）；喇叭座 J13/J15 |
| TF 卡 | SDIO 4-bit：CLK=GPIO24、CMD=GPIO25、D0..D3=GPIO20..23、卡座控制=GPIO39 |
| I2C0 总线 | SDA=GPIO0、SCL=GPIO1：ES8389(`0x10`)、触摸(`0x14`/`0x5D`)、摄像头 SCCB(`0x3C`) |
| 存储 / 内存 | 16 MB Flash（SPI QIO 80 MHz）、16 MB Octal PSRAM 250 MHz |

### 3.6 软件适配点（代码内以 `[LOCAL PATCH 2026-09-27]` / `[LOCAL PATCH 2026-09-30]` 标注，写明原因与回滚方法）

1. 按 3.2 / 3.3 修改引脚定义与面板时序；
2. **LVGL 绘制缓冲改放 PSRAM**：三重局部缓冲 3 × 800 × 160 × 2 ≈ 750 KB，内部 RAM 放不下（否则 `Display start failed`，`app_main` 提前返回）；帧缓冲与绘制缓冲都在 16 MB PSRAM；
3. 面板自动识别（见 3.4）；
4. **`[LOCAL PATCH 2026-09-30]` 触摸 RST 复位后交还为浮空输入**：
   - **位置**：`common_components/esp_lcd_touch_gt911/esp_lcd_touch_gt911.c` → `gt911_hw_reset()` 末尾的 `release_pins:` 出口（`gpio_set_direction(GPIO_MODE_INPUT)` ＋ `gpio_set_pull_mode(GPIO_FLOATING)`；RST=GPIO61 交还，INT=GPIO60 同样交还）；
   - **原因**：**GPIO61 一脚本三角色**——GT911 的 RST ＋ BOOT 键 ＋ esptool 经 RTS 拉的自动下载脚（见 3.2 说明）。复位脉冲结束后若仍把它留在「推挽输出高」，就会顶住 BOOT 键与烧录器，表现为偶发 `No serial data received`（烧不进 / 上电被拖住）；
   - **与恢复路径兼容**：`gt911_recover()` → `gt911_hw_reset()` 进入时会先 `gpio_reset_pin()` / `gpio_config()` 重新夺回该脚，所以「已交还」不影响下一次复位；
   - **失败路径同样交还**：复位流程里任何一步失败都会跳到同一个 `release_pins:` 出口（`ESP_GOTO_ON_ERROR`），不会把脚留在推挽输出态；
   - **回滚方法**：删掉 `release_pins:` 标签下的 4 行 `gpio_set_*`，并把 `esp_err_t ret` / `ESP_GOTO_ON_ERROR` 改回 `ESP_RETURN_ON_ERROR` ＋ `return ESP_OK;`，即回到 2026-09-30 之前的行为。

### 3.7 对应代码位置

| 位置（BSP 组件内） | 内容 |
|---|---|
| `common_components/esp32_s31_korvo/include/bsp/esp32_s31_korvo.h` | RGB 数据脚、背光脚、触摸 RST/INT、摄像头相关脚定义 |
| `common_components/esp32_s31_korvo/include/bsp/display.h` | 面板时序（PCLK 与消隐） |
| `common_components/esp32_s31_korvo/esp32_s31_korvo.c` | 显示/触摸初始化、面板自动识别、绘制缓冲放 PSRAM |
| `common_components/esp_lcd_touch_gt911/` | GT911 驱动（地址探测、复位时序、只读配置校验） |

---

## 四、编译 / 烧录 / 上电自检

### 4.1 编译、烧录、抓日志

```powershell
cd <PROJECT>            # <PROJECT> = 仓库内 factory_demo 目录
idf.py build
idf.py -p <COMx> -b 460800 flash monitor
& python capture_touch3.py 1 45 monitor_xxx.txt --port=<COMx>   # 抓串口日志
```

- 环境变量、激活脚本与排错（`<IDF_PATH>` / `<TOOLS_PATH>` / `<PYENV>` / `<PY>` / `<COMx>` 占位符口径，换机器只改参数表）见
  [`factory_demo/factory_demo_环境配置与编译指南.md`](factory_demo/factory_demo_环境配置与编译指南.md)。
- `managed_components/` 已随包提供，可**离线编译**；重新拉取依赖参考 `factory_demo/dependencies.lock`。
- Windows GBK 控制台需 `set PYTHONUTF8=1 && idf.py build`，否则 coffee 素材 PJPG 转换会报 `UnicodeEncodeError`（已写入 `.vscode/settings.json`）。
- **偶发 `No serial data received`**（烧录连不上 / 上电被拖住）：这是 GPIO61 一手三角色导致的（GT911 RST ＋ BOOT 键 ＋ esptool RTS，见 3.2），
  固件已由 `[LOCAL PATCH 2026-09-30]` 在复位脉冲结束后把该脚交还为浮空输入（见 3.6）。可自检手上固件是否含该补丁：

  ```powershell
  python -c "d=open(r'build/esp32_s31_korvo_factory_demo.bin','rb').read();print(b'handed back as a floating input' in d)"
  # 输出 True = 含补丁；False = 是旧固件（含 4.2 的整包基线）
  ```

  应急手段：烧录时**按住 BOOT 键**再点复位（等价于手动进下载模式）。

### 4.2 整包烧录（从 `0x0` 整片写）

```powershell
python -m esptool --chip esp32s31 -p <COMx> -b 460800 --no-stub write-flash `
  --flash-mode dio --flash-freq 80m --flash-size 16MB 0x0 "factory_merged（触摸正常）.bin"
```

> `--no-stub` 必须保留。
>
> **注意：仓库里现成的整包是历史基线，不含 RST 高阻补丁。** `factory_demo/build/factory_demo_merged*.bin`、
> `出厂烧录测试esp-idf版本/factory_demo_merged*.bin`、`出厂烧录测试esp-idf版本/Red-Hare-5_GT911_正常版.bin`
> （均为 2026-09-30 生成）都早于 `[LOCAL PATCH 2026-09-30]`，
> 用它们整片写会退回「触摸正常但烧录偶发 `No serial data received`」的旧行为。要带上该补丁，请走 4.1 的
> `idf.py build` ＋ `idf.py flash`（app 分区 `0x10000`，见 4.3），或先用当前 build 重新合并整包后再整片写。
> 另注：上面示例里的 `factory_merged（触摸正常）.bin` 是占位名，仓库内实际文件名为 `factory_demo_merged_16MB.bin`。

### 4.3 关键配置与分区

| 分区 | 类型 | 偏移 / 大小 |
|---|---|---|
| `nvs` | data / nvs | `0x9000` / `0x6000` |
| `phy_init` | data / phy | `0xf000` / `0x1000` |
| `factory` | app | `0x10000` / 8 MB |
| `coffee_pjpg` | data / spiffs | `0x810000` / 6 MB |

其余要点：Flash QIO 16 MB、PSRAM 250 MHz + XIP、`FREERTOS_HZ=1000`、`FATFS_API_ENCODING_UTF_8=y`、
LVGL 适配器启用 FS / decoder / FPS 统计、FreeType 开启、摄像头选 OV3660 240×240 配置、
USB Host 支持 HUB 且控制传输缓冲 4096（UVC 枚举需要）。

### 4.4 上电自检（判断适配是否生效）

115200 串口应看到：

```
Initializing RGB LCD: 800x480 RGB565, pclk=33000000 Hz, fb_count=3
RGB LCD initialized
touch controller at I2C 0x14 identifies as 1158      ← GT1151Q 屏
GT1151 touch initialized (I2C 0x14, 100 kHz)
或
touch controller at I2C 0x5D identifies as 911       ← GT911 模块
GT911 touch initialized (I2C 0x5D, 100 kHz, 800x480, polled)
factory_audio: Audio service initialized
Mount SD card ... Type: SDSC
Scan complete: 12 MP3 files
Playing index ...
Speaker configured: 44100 Hz, 2 ch
Factory demo is ready
```

- 屏全黑但上述 LCD 行正常 → 检查**背光（GPIO38）**与屏座接线；
- 显示正常但触摸无效 → 检查**触摸 RST/INT（GPIO61/60）**与 I2C 是否被其它设备占用。

---

## 五、实验记录与文档索引（除注明外都在 `factory_demo/`）

| 文档 | 内容 |
|---|---|
| [`README.md`](factory_demo/README.md) | 出厂演示固件**功能清单与逐项详解**（原生 6 类 + 新增 3 项：MP3 播放 / 无线连接测试 / USB 摄像头；含资源统筹、编译与资源文件） |
| [`factory_demo_环境配置与编译指南.md`](factory_demo/factory_demo_环境配置与编译指南.md) | ESP-IDF v6.2 环境配置、编译/烧录/激活、高频报错排错（占位符口径） |
| [`mp3播放功能设计和问题解决说明.md`](factory_demo/mp3播放功能设计和问题解决说明.md) | TF 卡 MP3 播放器设计与问题排查（中文歌名、I2S 独占、PSRAM 缓冲等） |
| [`USB摄像头功能集成与调试记录.md`](factory_demo/USB摄像头功能集成与调试记录.md) | USB UVC 摄像头（USB Host）集成与调试 |
| [`无线连接功能测试规划.md`](factory_demo/无线连接功能测试规划.md) | Wi-Fi 6 / BLE 5.4 / Zigbee / Thread 测试规划与内存统筹 |
| [`RedHare5与ESP32_S31_KORVO硬件和驱动设计差异说明0928.md`](factory_demo/RedHare5与ESP32_S31_KORVO硬件和驱动设计差异说明0928.md) | 硬件与驱动差异**详版**（关键结论已并入本文第三节） |
| [`Red-Hare-5_GT911改造总结_20260930.md`](Red-Hare-5_GT911改造总结_20260930.md) | GT911 改造**全过程总结**（双屏自动识别 / RST 高阻补丁 / 音频回归；**仓库根目录**） |
| [`images/README.md`](factory_demo/images/README.md) | **实拍素材清单**：照片 / 视频的文件名、内容、引用位置与新增约定（见本文第八节） |

---

## 六、已知问题与下一步

### 6.1 音频音量（两版共用，避免再踩）

出现过的「音乐是沙沙噪声 / 完全没声音」**不是屏或官方代码的问题**，而是调试期间的改动造成：
音量 90 ＋ 把 ES8389 模拟输出电平 `0x62` 提到 `0xCC` → 削波。**官方默认音量 55 是正常的**，
音量 55 → 85 只属于「音量增强」选项，不是修复项。

- 如需增大音量：**只改音量**（`factory_music_player_init()` 里的 `player->volume`），**不要同时动 `0x62`**。

### 6.2 GT911 若出现不报点

先做**只读检查**（`TEMP_GT911_PRERESET_READ=1` / `TEMP_GT911_TABLE_WATCH=1`），确认地址（`0x5D` / `0x14`）
与配置表版本 / 校验和，再决定是否补写（`TEMP_GT911_CONFIG_REPAIR`，默认关）。

### 6.3 GPIO61 一手三角色（已知限制，避免再踩）

- GPIO61 同时是 **GT911 的 RST** ＋ **BOOT 键** ＋ **esptool 经 RTS 拉的自动下载脚**。固件已在做完复位脉冲后把它**交还为浮空输入**（`[LOCAL PATCH 2026-09-30]`，见 3.6），因此**烧录不再偶发 `No serial data received`**。
- 副作用：**按 BOOT 键（或烧录器拉 RTS）会让 GT911 复位一次**，触摸短暂重初始化（屏幕与其它功能不受影响）。
- 彻底解决需要改板（例如把 CPT_RST 挪到一个独立 GPIO），属硬件改动，不在本固件范围内。
- 两条纪律：**不要**把这脚改回推挽输出常高；I2C0 也**不要**改回 400 kHz（见 3.4）。

### 6.4 下一步实验方向

1. 测试播放 TF 卡的 mp4 视频文件；
2. Zigbee 3.0 / Thread 1.4 协议栈级组网（集成 esp-zigbee-sdk / OpenThread）；
3. 真 802.11ax 吞吐测试（需外接支持 11ax 的射频，如 ESP32-C6 协同）；
4. 每改一处：`build → flash → capture_touch3.py 抓日志 → git commit`，并记下「改了哪些文件、改了哪几行」。

---

## 七、协作纪律

- 分支：`gt911-port`（实验基础版）、`main`（GT1151Q 全功能正常基线）；本次提交 `01c5714`。
- Gitee：`w7y7x7/esp32-s31-korvo`（私有）、`w7y7x7/esp32-s31-korvo-factory-demo`（私有）。
- 可编译的整包 bin 必须随源码一起留档（只留 bin 会带来「源码对不上」的麻烦）。

1. **改前先备份**：源码、BSP、可编译的整包 bin，都要留。
2. **写芯片 NVM 之前先完整 dump**（GT911 出厂表已经丢过一次，无法恢复）。
3. **一次只改一处**，改完立刻「编译 → 烧录 → 抓串口 → git commit」，保证任何一步都能回退。
4. 屏幕类改动优先核对**引脚 / 时序 / 背光 / 缓冲位置**这四件事，再怀疑软件逻辑。

---

## 八、实拍素材与视频

全部实拍素材放在 [`factory_demo/images/`](factory_demo/images/)（清单与新增约定见该目录 [`README.md`](factory_demo/images/README.md)），本文按下列位置引用。

### 8.1 照片（7 张）

| 文件 | 内容 | 本文引用位置 |
|---|---|---|
| [`red-hare-5-board.jpg`](factory_demo/images/red-hare-5-board.jpg) | 整机正面，4.3" 800×480 RGB 屏点亮**工厂测试主页**（`Red Hare 5` / `LCD/Camera/Audio/SD`） | 篇首首图；2.4 主界面布局 |
| [`red-hare-5-whole.jpg`](factory_demo/images/red-hare-5-whole.jpg) | 整机 3/4 视角：屏 + 可调角度摄像头支架 + 喇叭 + RedHare5 PCB 层叠 | 图 1-1（1.1） |
| [`red-hare-5-pinout.jpg`](factory_demo/images/red-hare-5-pinout.jpg) | PCB 正面：树莓派 40P 扩展接口、LCD RGB 排线座、TF 卡座、摄像头 FPC、USB2.0 HOST | 图 3-2（3.1） |
| [`red-hare-5-pcb.jpg`](factory_demo/images/red-hare-5-pcb.jpg) | PCB 背面丝印：板名 `赤兔五号 V01 / Red Hare 5` + 树莓派 40P ↔ LCD-spi 引脚对照表 | 图 3-1（3.1） |
| [`red-hare-5-camera-angle.jpg`](factory_demo/images/red-hare-5-camera-angle.jpg) | 摄像头安装角度（白色可调支架 + FPC） | 图 2-2（2.2（4）） |
| [`正面操作照片.jpg`](factory_demo/images/正面操作照片.jpg) | 触摸操作实拍（咖啡机演示 `Customize` 页） | 图 2-1（2.2（3）） |
| [`和小智对话画面截图.jpg`](factory_demo/images/和小智对话画面截图.jpg) | 小智 AI 语音对话**画面截图**（截取自视频实录） | 图 8-1（8.2 视频画面） |

### 8.2 视频（2 段）

| 视频 | 体积 | 内容 |
|---|---|---|
| [`小智对话视频实录1.mp4`](factory_demo/images/小智对话视频实录1.mp4) | ≈ 5.5 MB | 实机演示实录 1 |
| [`小智对话视频实录2.mp4`](factory_demo/images/小智对话视频实录2.mp4) | ≈ 12 MB | 实机演示实录 2 |

![小智 AI 语音对话画面截图（取自视频实录画面）](factory_demo/images/和小智对话画面截图.jpg)

> **图 8-1**：小智 AI 语音对话画面截图（视频实录画面，用于示意两段 mp4 的实际内容）。

> - Markdown 不内嵌播放 mp4：点击文件名即可下载后用本地播放器观看；若发布平台支持 `<video>` 标签，可改为
>   `<video src="factory_demo/images/小智对话视频实录1.mp4" controls width="720"></video>`。
> - 视频文件名沿用采集时的命名，内容说明请以实际视频为准（如需在 README 中写明测试项，请补充一句描述）。
