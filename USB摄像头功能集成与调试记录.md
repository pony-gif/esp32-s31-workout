# USB 摄像头功能集成与调试记录

> 日期：2026-08-27
> 平台：ESP32_S31_RedHare5（赤兔五号，由乐鑫原厂 ESP32_S31_KORVO 二次开发）
> 结论：✅ **USB 摄像头（UVC）预览功能验证通过**

---

## 1. 概述

在 ESP32_S31_RedHare5 出厂演示固件（UI 标题 Red Hare 5）主页 Camera 卡片中，新增一块 **240×240 USB 摄像头画布**，与板载
DVP 摄像头画布**并排显示**：

- **左**：DVP 板载摄像头（OV3660，240×240 直通）
- **右**：USB 摄像头（UVC 免驱，MJPEG / YUY2）

USB 摄像头未接入时，右侧画布显示 "Camera / Waiting for USB camera..." 占位文本；**获取到首帧后
自动隐藏文本、显示实时图像**。状态栏实时显示 `USB: OK 640x480` 等流状态。

---

## 2. 硬件与依赖

| 项 | 说明 |
|----|------|
| 硬件 | ESP32_S31_RedHare5 板载 USB Host（Full-Speed） |
| 摄像头 | UVC 免驱摄像头（本次使用 OV5640/OV2640 类转接板，MJPEG 输出） |
| UVC 驱动 | `espressif/usb_host_uvc`（`^2.5.0`，经 `esp_video` 依赖自动引入） |
| JPEG 解码 | `espressif/esp_new_jpeg`（`^1.0.2`，软件解码，预编译库） |
| 参考样例 | `esp-usb-master/.../basic_uvc_stream`（可探测、可出流的官方 UVC Host 例程） |

---

## 3. 集成步骤（代码改动）

### 3.1 新增 UVC 预览模块 `main/factory_demo_uvc.c/h`

API 与既有 `factory_demo_camera` 对齐：

```
factory_uvc_init()            创建互斥锁 / 帧队列 / 信号量（等待设备、断开）
factory_uvc_start()           创建预览任务（等待 USB Host 就绪 → uvc_host_install → 循环等设备）
factory_uvc_attach_canvas()   挂接 LVGL 240×240 RGB565 画布
factory_uvc_set_render_enabled()  Coffee 屏切换时暂停/恢复渲染
factory_uvc_get_snapshot()    UI 刷新取状态
factory_uvc_deinit()          彻底清理（释放队列/信号量/互斥锁/解码缓冲）
```

核心流程（对齐 `basic_uvc_stream` 探测链路）：

```
app_main 启动
  └─ factory_usb_hid_init()          # USB Host 安装（HID 模块，最先执行）
  └─ factory_uvc_start()
       └─ factory_uvc_task
            ├─ wait factory_usb_hid_wait_usb_host_ready()
            ├─ uvc_host_install(&driver_config)      # create_background_task=true
            ├─ 等待 UVC_HOST_DRIVER_EVENT_DEVICE_CONNECTED
            ├─ uvc_host_get_frame_list()             # 打印摄像头支持的格式
            ├─ 优选 MJPEG 640×480（自动找最接近 640×480 的 MJPEG，回退 YUY2）
            └─ uvc_host_stream_open → start → 收帧循环
                 ├─ 帧回调 xQueueSend（队列满则丢帧）
                 └─ 处理任务：MJPEG→esp_new_jpeg→RGB565→裁剪缩放→画布 / YUY2→转换→画布
```

### 3.2 USB HID 模块同步辅助 `factory_demo_usb_hid.c/h`

- 新增 `s_usb_host_ready_sem` 二值信号量 + `s_usb_host_ready_ok` 标志：
  `usb_host_install()` 成功/失败均 give 信号量，`s_usb_host_ready_ok` 区分结果。
- 新增 `factory_usb_hid_wait_usb_host_ready(ticks)`：
  - `ESP_OK` = USB Host 安装成功
  - `ESP_ERR_INVALID_STATE` = USB Host 安装失败（如内部 RAM 不足）
  - `ESP_ERR_TIMEOUT` = 超时

### 3.3 主界面双画布 `main/main.c`

- `factory_demo_app_t` 增加 `factory_uvc_t uvc` 及 UVC 画布/状态标签字段。
- Camera 卡片加宽 **484 → 500**（右边缘恰接右侧栏起点 524），两个 240×240 画布并排（12px 间隙）。
- 原 "Camera" 标题与说明文字改为 USB 画布的占位文本，首帧到达后隐藏。
- `factory_ui_refresh_now()` 每 100ms：读取 UVC 快照 → 切换占位/图像 → 刷新 `USB: xxx status`。

### 3.4 构建配置

`main/CMakeLists.txt`：

```cmake
SRCS ... "factory_demo_uvc.c"
```

`main/idf_component.yml`：

```yaml
dependencies:
  espressif/usb_host_uvc: "^2.5.0"
  espressif/esp_new_jpeg: "^1.0.2"
```

`sdkconfig` / `sdkconfig.defaults`（关键，见第 4 节）：

```
CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE=4096
CONFIG_USB_HOST_HW_BUFFER_BIAS_IN=y
```

---

## 4. 关键配置与原因

| 配置 | 值 | 原因 |
|------|-----|------|
| `CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE` | **4096** | USB Host 用该缓冲**一次读取完整配置描述符**；UVC 摄像头配置描述符较大（>1024B），256/1024 都不够，枚举失败 |
| `CONFIG_USB_HOST_HW_BUFFER_BIAS_IN` | y | UVC/HID 都是 IN 方向大数据，IN 方向 DMA FIFO 偏置 |
| `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY` | y | 任务栈自动放 PSRAM，缓解内部 RAM |
| USB 初始化顺序 | `app_main()` 最先 | 内部 RAM 充足时 `usb_host_install()`（含 4KB 控制传输缓冲）才能成功 |

---

## 5. 内存策略（外部 RAM 优先 / 退出释放）

| 资源 | 分配位置 |
|------|----------|
| UVC 帧缓冲（驱动内） | `advanced.frame_heap_caps = MALLOC_CAP_SPIRAM` |
| MJPEG 解码缓冲（~600KB@640×480） | `heap_caps_aligned_calloc(16, ..., MALLOC_CAP_SPIRAM)` |
| 帧格式列表 | `heap_caps_calloc(..., MALLOC_CAP_SPIRAM)`（用完即释放） |
| 240×240 画布缓冲 | `main.c` 中 `heap_caps_aligned_calloc(64, ..., MALLOC_CAP_SPIRAM)` |
| UVC 任务栈 / 驱动任务栈 | PSRAM（`CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`） |

**任务退出释放**：

- `factory_uvc_task` 退出：`uvc_host_uninstall()`（释放 UVC 驱动/客户端/控制传输）+ 释放解码缓冲 + 任务自删。
- 流退出：先 `uvc_host_stream_stop()`（设备在场时），排空帧队列归还驱动，再 `uvc_host_stream_close()`（释放 PSRAM 帧缓冲）。
- `factory_uvc_deinit()`：停止并等待任务退出，释放队列 / 信号量 / 互斥锁。

---

## 6. 调试过程与问题解决

### 问题 1：USB 摄像头探测不到、串口无打印

**现象**：插入 USB 摄像头无任何 "connected" 日志。

**排查**：对比 `basic_uvc_stream`（可探测）与本工程差异 → sdkconfig 中
`CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE` 本工程为 **256**，`basic_uvc_stream` 为 **4096**。

**根因**：`usb_host_get_config_desc()` 用该配置指定的缓冲一次性读取**完整配置描述符**。
UVC 摄像头配置描述符较大，256 字节缓冲不足 → 设备枚举失败。

**解决**：调至 **4096**（与官方样例一致）。

### 问题 2：改 4096 后 UI 显示 `USB:ERR`

**现象**：控制传输缓冲改 4096 后，UI 右侧画布状态变 `USB:ERR 240x240`。

**排查**：`factory_demo` 内部 SRAM 仅 512KB，`usb_host_install()` 在摄像头 / LVGL / 音频
之后执行，此时内部 RAM 已被大量占用；4096 的控制传输缓冲（较 256 多 ~3.8KB 内部 RAM）
成为压垮 `usb_host_install()` 的最后一根稻草。

**解决**：把 **USB Host 初始化提前到 `app_main()` 最前面**（内部 RAM 最充足时执行）。
DVP 摄像头帧缓冲走 PSRAM（`esp_video` 的 `DVP_MEM_CAPS` 含 `MALLOC_CAP_SPIRAM`），
因此提前 USB 不影响摄像头功能。

### 问题 3：仍无法定位时如何诊断

- UI 状态标签改为显示**具体状态文本**（`USB: ERR USB host install failed` / `USB host timeout` /
  `UVC install fail`），而不是仅 `ERR`。
- 错误路径打印 **heap 剩余量**（`heap_caps_get_free_size(MALLOC_CAP_INTERNAL / SPIRAM)`）。
- `factory_usb_hid_wait_usb_host_ready()` 区分超时 / 安装失败 / 成功。

### 问题 4：运行中 `W factory_uvc: USB frame buffer underflow`

**说明**：UVC 流传输过程中偶尔出现帧缓冲下溢，属于驱动正常的缓冲区机制提示
（`basic_uvc_stream` 同样处理），不影响图像显示。

> 提示：该警告打印较频繁属正常现象（每帧传输间隙的缓冲区状态提示），如需降低打印频率
> 可在 `factory_uvc_stream_cb()` 中按时间戳限流，或增大 `number_of_urbs` / `urb_size`。

**优化方向**（可选）：`stream_config.advanced` 增大 `number_of_urbs`（如 4）与
`urb_size`（如 10KB），可进一步降低 underflow 概率。

---

## 7. 验证结果

- ✅ USB 摄像头插入后正常枚举（`USB camera connected`、打印格式列表）。
- ✅ UVC 流建立并输出帧（`USB camera streaming started`）。
- ✅ 主页右侧 240×240 画布显示实时图像，状态 `USB: OK 640x480`。
- ✅ 占位文本随首帧到达自动隐藏。
- ✅ 热插拔：断开回到等待状态，重新插入自动恢复。

---

## 8. 使用说明

1. 编译烧录（Windows GBK 控制台需 `set PYTHONUTF8=1 && idf.py build`）。
2. 将 UVC 摄像头插入板载 USB Host 口。
3. 主页 Camera 卡片右侧画布显示实时图像；状态标签 `USB: OK WxH`。
4. 进入 Coffee / 无线测试屏时 UVC 渲染自动暂停，返回主页自动恢复。

---

## 9. 后续优化建议

- 解码帧率优化：640×480 MJPEG 软解占用 CPU，可尝试硬件 JPEG（`esp_video` JPEG 设备）或
  降低分辨率/帧率。
- 画布缩放：当前为最近邻，可改用 PPA（硬件缩放/旋转）提升画质。
- underflow 参数调优（见问题 4）。
- 多分辨率自动选择：当前优先 640×480，可按需优先 320×240 以降低 CPU/带宽。
