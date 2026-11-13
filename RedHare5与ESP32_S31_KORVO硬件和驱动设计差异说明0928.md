# RedHare5与ESP32_S31_KORVO硬件和驱动设计差异说明

> 文档日期：2026-09-28　｜　适用固件：`red-hare-5`（本仓库）
> 硬件平台补充信息：主控 **ESP32-S31**（16 MB Flash / 16 MB Octal PSRAM 250 MHz），
> 整机型号 **Red-Hare-5（赤兔5）**，自制 Chitu-5 PCB。原方案是指：ESP32_S31_KORVO官方开发板。

本文只讲**硬件设计差别**，以及这些差别导致的软件适配点。**音频、TF 卡、摄像头电路与官方方案一致**，没有做功能改动。

---

## 一、总览：三处硬件改动

| # | 改动 | 性质 | 影响范围 |
|---|---|---|---|
| 1 | **屏幕**（含接口改动） | 电气 + 机械 | RGB 数据引脚、背光脚、触摸线、面板时序、屏座接口 |
| 2 | **摄像头安装角度** | 机械 | 装配/拍摄角度，电气接口不变 |
| 3 | **屏接口由 40P FPC 改为树莓派 40P 扩展接口** | 结构/接口 | 屏与外部模块的接线方式、引脚定义随之调整 |

---

## 二、屏幕部分（差异最大，必须按本表改）

### 2.1 接口形式

| 项目 | 原方案 | Red-Hare-5 |
|---|---|---|
| 屏接口 | **40P FPC 排线座** | **树莓派 40P 扩展接口** |
| 屏模组 | 官方配套屏 | 4.3" 800×480 RGB（慧勤 WKS43WV048-WCT，GT1151Q 触摸），并**兼容正点原子 GT911 模块** |

### 2.2 RGB 数据/控制引脚映射（关键！两版**完全不同**）

| 信号 | 原方案 BSP 定义 | **Red-Hare-5（本设计）** |
|---|---|---|
| RGB DATA0..DATA4 | GPIO 8, 9, 10, 11, 12 | **GPIO 19, 33, 34, 35, 36** |
| RGB DATA5..DATA10 | GPIO 13, 14, 15, 16, 17, 18 | GPIO 13, 14, 15, 16, 17, 18（同） |
| RGB DATA11..DATA15 | GPIO 19, 33, 34, 35, 36 | **GPIO 8, 9, 10, 11, 12** |
| PCLK / DE / HSYNC / VSYNC | GPIO 40 / 43 / 44 / 45 | GPIO 40 / 43 / 44 / 45（同） |

> 说明：**低 5 位（B）与高 5 位（R）对调**。若沿用原方案定义，屏会出现不亮/颜色错乱；本设计已按上表在 BSP 中修正。

### 2.3 背光与屏控制脚

| 信号 | 原方案 | **Red-Hare-5** | 备注 |
|---|---|---|---|
| 屏背光 | 未使用（NC） | **GPIO38，高有效** | 背光不打开时串口显示初始化成功但屏全黑 |
| LCD_CS / MOSI / SCK | GPIO 38 / 60 / 61 | **NC** | 该屏纯 RGB 接口，无 SPI 命令通道；这三脚在本设计另作他用 |
| LCD_DISP_EN | NC | NC | 不使用 |
| 触摸 RST / INT | NC / NC | **GPIO61 / GPIO60** | 与触摸控制器共用 I2C（SDA=GPIO0，SCL=GPIO1）；**GPIO61 另兼 BOOT 键与 esptool 的 RTS 自动下载脚**，固件在复位脉冲结束后把它交还为浮空输入（`[LOCAL PATCH 2026-09-30]`），否则推挽拉高会顶住两者、偶发 `No serial data received` |
| CAMERA_GM_FK（原用于此脚） | GPIO 38 | **NC** | GPIO38 已改为屏背光 |

### 2.4 面板时序

| 参数 | 原方案 | **Red-Hare-5（33 MHz）** |
|---|---|---|
| 像素时钟 PCLK | 26 MHz | **33 MHz** |
| HSYNC 脉宽 / 后沿 / 前沿 | 1 / 40 / 20 | **48 / 88 / 40** |
| VSYNC 脉宽 / 后沿 / 前沿 | 1 / 10 / 5 | **3 / 32 / 13** |
| 行场总计 | — | 976 × 528，刷新约 64 Hz |

（33 MHz 与上表消隐参数取自该屏模组厂商的参考程序，实测该组合显示正常。）

### 2.5 触摸控制器（两种屏兼容）

| 项目 | GT1151Q 屏（本机标配） | GT911 模块（兼容） |
|---|---|---|
| 芯片标识（0x8140） | `1158` | `911` |
| I2C 地址 | `0x14` | **`0x14` 或 `0x5D`**，由上电瞬间 INT 电平决定（低→0x5D，高→0x14） |
| 驱动 | 官方 GT1151 驱动 | 本地 GT911 驱动（含复位时序与地址探测） |

固件开机先读 0x8140，自动切换到对应驱动，无需手动改配置。

### 2.6 由此带来的软件适配点（已在 BSP 中实现）

1. 按 2.2/2.3 修改引脚定义，按 2.4 修改时序；
2. **LVGL 绘制缓冲改放 PSRAM**：三重局部缓冲 3 × 800 × 160 × 2 ≈ 750 KB，内部 RAM 放不下（否则 `Display start failed`）；本设计把帧缓冲与绘制缓冲都放在 16 MB PSRAM；
3. 面板自动识别（见 2.5）。

---

## 三、摄像头部分

| 项目 | 原方案 | Red-Hare-5 |
|---|---|---|
| 电气接口 | DVP 并口 + SCCB（与触摸/音频共用 I2C0：SDA=GPIO0，SCL=GPIO1） | **不变** |
| 安装角度 | 官方角度 | **改进安装角度**（机械件调整，更符合教学/演示取景） |
| 固件 | 官方摄像头代码 | **不变**（未做功能修改） |

---

## 四、确认未改动的部分（与原方案一致）

| 子系统 | 关键引脚/器件 |
|---|---|
| 音频 | ES8389（I2C0 地址 0x10）＋ 2×NS4150 功放；I2S：MCLK=GPIO2、SCLK=GPIO3、LRCLK=GPIO4、SDOUT=GPIO5、DSIN=GPIO6；功放使能 PA_CTRL=**GPIO7**（高有效）；喇叭座 J13/J15 |
| TF 卡 | SDIO 4-bit：CLK=GPIO24、CMD=GPIO25、D0..D3=GPIO20..23、卡座控制=GPIO39 |
| I2C0 总线 | SDA=GPIO0、SCL=GPIO1，上面挂：ES8389(0x10)、触摸(0x14/0x5D)、摄像头 SCCB(0x3C) |
| 存储/内存 | 16 MB Flash（SPI QIO 80 MHz）、16 MB Octal PSRAM 250 MHz |

---

## 五、上电自检（判断适配是否生效）

串口（115200）应看到：

```
Initializing RGB LCD: 800x480 RGB565, pclk=33000000 Hz, fb_count=3
RGB LCD initialized
touch controller at I2C 0x14 identifies as 1158      ← GT1151Q 屏
GT1151 touch initialized (I2C 0x14, 100 kHz)
或
touch controller at I2C 0x5D identifies as 911       ← GT911 模块
GT911 touch initialized (I2C 0x5D, 100 kHz, 800x480, polled)
Factory demo is ready
```

若屏全黑但上述 LCD 行正常 → 检查背光（GPIO38）与屏座接线；
若显示但触摸无效 → 检查触摸 RST/INT（GPIO61/60）与 I2C 是否被其它设备占用。

---

## 六、对应代码位置（便于复核）

| 位置（BSP 组件内） | 内容 |
|---|---|
| `include/bsp/` 下的板级头文件 | RGB 数据脚、背光脚、触摸 RST/INT、摄像头相关脚定义 |
| `include/bsp/display.h` | 面板时序（PCLK 与消隐） |
| 组件根目录的板级 `.c` 文件 | 显示屏/触摸初始化、面板自动识别、绘制缓冲放 PSRAM |
| `common_components/esp_lcd_touch_gt911/` | GT911 触摸驱动（地址探测、复位时序、只读配置校验） |

以上四处均以 `[LOCAL PATCH 2026-09-27]` 标注，并写明原因与回滚方法。另有一处 `[LOCAL PATCH 2026-09-30]`：GT911 复位脉冲结束后把 RST（GPIO61）与 INT（GPIO60）交还为浮空输入，修正 GPIO61 与 BOOT 键、esptool RTS 共用导致的偶发 `No serial data received`（位置：`esp_lcd_touch_gt911.c` 的 `gt911_hw_reset()` 末尾 `release_pins:` 出口；回滚方法见上级 README 的 3.6）。
