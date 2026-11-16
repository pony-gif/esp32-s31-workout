/*
 * device_usage.h —— 精简的真实设备占用日志
 *
 * 启动只打印 3 行精确汇总（Flash app/model 分区、内部 RAM/PSRAM、模型状态）；
 * 之后按 APP_CFG_USAGE_LOG_PERIOD_MS 做静默检测，仅在内存明显下降或刷新
 * 历史最低水位时打印一行。稳定运行时串口不产生任何周期性资源日志。
 * 所有数值均来自运行时查询，不使用预估值。
 */
#ifndef DEVICE_USAGE_H
#define DEVICE_USAGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 启动 3 行精确汇总；同时记录周期检测的基线。 */
void device_usage_print_boot(void);
/* 周期检测入口：仅在内存下降超过 APP_CFG_USAGE_LOG_DELTA_KB 或刷新历史
 * 最低水位时打印一行，稳定时完全静默。 */
void device_usage_print_periodic(void);
/* 启动静默周期检测；重复调用不会创建多个定时器。 */
void device_usage_start_periodic(void);

#ifdef __cplusplus
}
#endif

#endif /* DEVICE_USAGE_H */
