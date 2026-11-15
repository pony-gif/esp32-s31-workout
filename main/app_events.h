/*
 * app_events.h —— 基于 FreeRTOS 队列的事件总线封装（契约层）
 *
 * 事件总线拓扑（箭头方向即数据流向，禁止反向调用）：
 *
 *   capture_task                 inference_task              evaluator_task
 *   (采集/复用帧缓冲)            (模型推理/填关键点)          (纯 C 评估)
 *        |  EVT_FRAME_READY          |  EVT_FRAME_READY          |
 *        +-------------------------> +-------------------------> |
 *                                                                |
 *                          +-------------------------------------+
 *                          |                                     |
 *                          v                                     v
 *                       ui_task                              voice_task
 *                 (只订阅事件, LVGL 仅此任务)              (语音提示/播报)
 *
 *   evaluator_task 产出 EVT_REP_COUNTED / EVT_ERROR_DETECTED /
 *   EVT_POSTURE_WARN / EVT_SET_COMPLETE / EVT_MODE_CHANGED；
 *   voice_task 产出 EVT_CMD_*；系统监控产出 EVT_SYS_LOW_MEM / EVT_SYS_ERROR。
 *
 * 线程规则：
 *   1. 本封装的所有函数只允许在「任务上下文」调用。内部含日志打印、
 *      溢出丢弃重试等相对耗时的操作，禁止在 ISR 中调用。
 *      ISR 只应置标志，由所属任务在下一次循环里投递事件。
 *   2. frame 字段只传递复用帧缓冲的指针，不拥有所有权、不拷贝图像
 *      （见 app_contract.md 的帧缓冲复用约定）。
 *   3. 队列满时不静默丢事件：溢出计数 + 限频日志 + 可配置丢弃策略。
 */
#ifndef APP_EVENTS_H
#define APP_EVENTS_H

#include <stdint.h>
#include "app_types.h"
#include "app_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 返回码（命名常量，不是业务阈值，故不与 app_config.h 混淆）。 */
#define APP_EVENTS_OK            (0)
#define APP_EVENTS_ERR_ARG       (-1)
#define APP_EVENTS_ERR_NO_MEM    (-2)
#define APP_EVENTS_ERR_TIMEOUT   (-3)
#define APP_EVENTS_ERR_FULL      (-4)

/* 传给 app_events_send() 时表示「使用创建总线时配置的默认超时」。 */
#define APP_EVENTS_USE_DEFAULT_TIMEOUT (0xFFFFFFFFu)

/*
 * 事件负载。生产者填 type / value / frame；总线负责填 seq 与 timestamp_ms。
 * value 承载标量语义（次数、错误码位掩码、目标模式等），frame 为可选指针。
 */
typedef struct {
    int32_t  type;          /* sys_event_t */
    uint32_t seq;           /* 写: 事件总线 */
    uint32_t timestamp_ms;  /* 写: 事件总线 */
    int32_t  value;         /* 写: 生产者 */
    void    *frame;         /* 写: 生产者；指向复用的 pose_frame_t，不拷贝图像 */
} app_event_t;

/* 总线创建参数。传 NULL 时取 app_config.h 中的默认值。 */
typedef struct {
    uint32_t queue_length;      /* 单位: 条 */
    uint32_t send_timeout_ms;   /* 单位: ms；0 = 非阻塞 */
    uint8_t  drop_policy;       /* APP_CFG_EVENT_DROP_* */
    uint8_t  reserved[3];       /* 显式填充 */
} app_event_bus_config_t;

/* 不透明句柄，避免上层依赖 FreeRTOS 头文件。 */
typedef struct app_event_bus_s app_event_bus_t;

/*
 * 创建事件总线。成功时通过 out_bus 返回句柄。
 * 返回 APP_EVENTS_OK / APP_EVENTS_ERR_ARG / APP_EVENTS_ERR_NO_MEM。
 */
int32_t app_events_create(const app_event_bus_config_t *cfg, app_event_bus_t **out_bus);

/*
 * 发送事件。timeout_ms 为 0 时非阻塞，否则按毫秒等待队列腾出空间。
 * 队列满时按创建时的丢弃策略处理，并累计溢出计数与限频日志。
 * 仅任务上下文可调用。
 */
int32_t app_events_send(app_event_bus_t *bus, const app_event_t *evt, uint32_t timeout_ms);

/*
 * 接收事件。timeout_ms 为 0 时非阻塞；用 APP_CFG 之外的 portMAX_DELAY
 * 语义由调用方显式传入（FreeRTOS 常量，调用方自行 include）。
 * 仅任务上下文可调用。
 */
int32_t app_events_receive(app_event_bus_t *bus, app_event_t *out_evt, uint32_t timeout_ms);

/* 累计溢出次数（含被策略丢弃的事件），只读。 */
uint32_t app_events_overflow_count(const app_event_bus_t *bus);

/* 销毁总线并释放内存；传入 NULL 安全。 */
void app_events_destroy(app_event_bus_t *bus);

#ifdef __cplusplus
}
#endif

#endif /* APP_EVENTS_H */
