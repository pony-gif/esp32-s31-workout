# 姿态训练终端 · 模块边界与线程契约（契约层，后续各段不得擅自改动）

本文件与 `app_types.h` / `app_config.h` / `app_events.h` / `mock_pose_source.h`
共同构成本工程的公共契约。这里只规定边界与规则，不实现业务逻辑。

## 1. 模块划分与事件总线拓扑

```
capture_task              inference_task              evaluator_task
(采集/复用帧缓冲)          (esp-dl 推理/填关键点)      (纯 C 姿态评估)
     |  EVT_FRAME_READY        |  EVT_FRAME_READY          |
     +----------------------->  +------------------------>  |
                                                            |
                        +-----------------------------------+
                        |                                   |
                        v                                   v
                     ui_task                            voice_task
              (只订阅事件, LVGL 唯一入口)            (语音提示/播报)
```

- `evaluator_task` 产出 `EVT_REP_COUNTED` / `EVT_ERROR_DETECTED` /
  `EVT_POSTURE_WARN` / `EVT_SET_COMPLETE` / `EVT_MODE_CHANGED`。
- `voice_task` 产出 `EVT_CMD_*`；系统监控产出 `EVT_SYS_LOW_MEM` / `EVT_SYS_ERROR`。
- 事件只经 `app_events` 队列传递，**禁止模块间直接函数调用或共享全局变量**。
- 事件的 `frame` 字段只传指针，不传图像副本。

## 2. UI 层

- UI 层**只订阅事件**。禁止 include `esp-dl`、`esp-sr`、`esp_video`、
  `esp_cam_sensor` 以及任何摄像头/BSP 私有头文件。
- UI 只依赖 `app_types.h` / `app_events.h` / `app_config.h` 与 LVGL 自身头文件。
- 现有 `ui/screens/` 咖啡机页面保持不动，新页面增量添加。

## 3. 评估模块（pose_eval）

- **必须是纯 C**：仅允许标准 C 头文件与 `<math.h>`，
  禁止 include 任何 ESP-IDF / LVGL / BSP / FreeRTOS 头文件。
- 接口固定为：输入 `pose_frame_t`，输出 `eval_result_t`。
- 由于不依赖任何板级头文件，可直接用
  `gcc -std=c11 -Wall -Wextra` 在 PC 上编译并做单元测试；
  `mock_pose_source` 即为该测试提供确定性输入。

## 4. LVGL 线程规则

- LVGL 非线程安全：**所有 `lv_*` 调用只能在 `ui_task` 中执行**。
- 其它任务（采集、推理、评估、语音）只能向事件总线投递事件，
  禁止直接创建/修改控件、禁止直接刷新骨架。
- 工程使用 `esp_lvgl_adapter` 管理 LVGL 线程；`ui_task` 的创建与亲和性
  沿用该组件的现有实现，不在本契约里重复创建。

## 5. 帧缓冲复用

- 摄像头帧缓冲由 `capture_task` 统一申请并复用；事件里只传
  `pose_frame_t *`，**禁止重复拷贝整幅图像**。
- 消费方（推理/UI）必须在下一次采集覆盖前完成读取；
  需要跨帧保留的数据只保留关键点与标量，不保留图像指针。
- 帧的所有权与释放时机由 `capture_task` 负责，其它任务不得释放。

## 6. 双核任务绑定策略（依据现有 BSP，不硬编码核心号）

- 芯片为双核 RISC-V 320 MHz，`CONFIG_FREERTOS_HZ=1000`，PSRAM 已启用。
- 本工程现有做法可直接参照：`main/factory_demo_usb_hid.c` 使用
  `xTaskCreatePinnedToCore()` 固定核心，`main/factory_demo_uvc.c` 使用
  `tskNO_AFFINITY`，`esp_lvgl_adapter` 自行管理 LVGL 线程栈与亲和性。
- 因此契约**不写死核心号**：实现层应先读取上述 BSP/adapter 的实际分配，
  再把采集/推理任务放到与 LVGL 线程不同的核心；轻量任务（评估、语音）
  可用 `tskNO_AFFINITY`。若 BSP 后续调整，只需改实现层，不动本契约。

## 7. 长度归一化统一约定（避免循环依赖）

- 尺度标定**只做一次**：在 READY 站立帧，用用户在 UI 输入的站立身高
  （单位 cm）与该帧 `nose → ankle` 的像素距离建立对应关系。
- 标定完成后**固定该像素尺度**，整次训练复用，不随帧重新计算。
- **禁止用关键点反推身高**：身高是用户输入的已知量，若再从关键点估算
  会形成「用姿态推身高、再用身高归一姿态」的循环依赖。
- 所有跨人、跨机位比较的角度与长度，一律先除以该固定尺度再判定；
  相关门限集中在 `app_config.h`（`APP_CFG_JUMP_TORSO_RATIO`、
  `APP_CFG_LIMB_RATIO_MIN/MAX` 等）。

## 8. 配置与错误码

- 所有阈值、门限、帧数、几何常量只在 `app_config.h` 定义，
  每条标注单位与来源（开题报告原文 / 官方示例 / 初值待标定）。
- 错误码用 `pose_error_t` 位掩码组合，UI 与语音按位解析，
  不新增平行的字符串错误体系。
- 事件队列溢出必须累计计数并打限频日志，关键事件
  （`EVT_SYS_ERROR` / `EVT_REP_COUNTED` / `EVT_SET_COMPLETE` /
  `EVT_MODE_CHANGED`）不允许被丢弃策略主动移除。

## 9. 中断约束

- `app_events` 的发送/接收/销毁只允许在任务上下文调用；
  内部含日志与溢出重试，禁止在 ISR 中调用。
- ISR 只做置标志等最短操作，由所属任务在下一轮循环投递事件。

## 10. 禁止事项（与公共契约一致）

不训练/替换姿态模型（固定 `espdet_yolo11n_pose_160_160_coco.espdl`）、
不改 `ui/screens/` 现有页面、不改 `build/`、不手工编辑 `dependencies.lock`、
不启用 Wi-Fi/BLE/网络、不上传或保存原始图像、不臆造 API、
不用 `#if 0`、不留 TODO 占位、不写省略实现。
