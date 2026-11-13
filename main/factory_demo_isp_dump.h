/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief OV3660 ISP 参数 dump 总开关
 *
 * 置 0 时本模块整体编译为空实现，不产生任何 SCCB 访问与日志。
 */
#define FACTORY_ISP_DUMP_ENABLE 1

/**
 * @brief dump 触发阶段（仅用于日志区分，便于对比两份快照）
 */
typedef enum {
    /* S_FMT 之后 / STREAMON 之前：读回 sensor 默认初始化表原值（移植到别家
     * OV3660 时以这一份为准）。 */
    FACTORY_ISP_DUMP_STAGE_INIT = 0,
    /* 首帧之后：AEC/AWB 已收敛，读回运行中的动态值（用于比对别家模块）。 */
    FACTORY_ISP_DUMP_STAGE_STREAMING,
    /* 用户点击主界面 "ISP" 按钮时触发。 */
    FACTORY_ISP_DUMP_STAGE_ON_DEMAND,
} factory_isp_dump_stage_t;

/**
 * @brief 异步打印 OV3660 的 ISP 主要寄存器（79 个，13 组）到串口日志
 *
 * 内部自建一次性任务（栈 4KB、优先级 4）完成 SCCB 读取与打印，调用者
 * （LVGL 线程或 camera task）不会被阻塞。同一时刻只执行一次 dump，期间到来的
 * 请求会排队（最多缓冲 1 个）待当前 dump 结束后执行。
 *
 * @note 必须保证 DVP 设备（/dev/video2）已被 BSP camera 打开，否则应用层会成为
 *       第一个 open 者，从而触发 DVP 设备初始化；本函数自身不做该检查，调用方
 *       需保证预览已启动或正在启动。
 *
 * @param stage 触发阶段，仅用于日志区分
 */
void factory_isp_dump_log(factory_isp_dump_stage_t stage);

#ifdef __cplusplus
}
#endif
