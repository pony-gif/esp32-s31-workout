/*
 * app_events.c —— FreeRTOS 队列事件总线实现（契约层）
 *
 * 只使用工程内已实际使用或已在 IDF 头文件确认过的 API：
 *   xQueueCreate / xQueueSend / xQueueReceive / vQueueDelete（freertos/queue.h）
 *   xTaskGetTickCount / pdMS_TO_TICKS / portTICK_PERIOD_MS（freertos）
 *   ESP_LOGW / ESP_LOGI / ESP_LOGE（esp_log.h）
 * 不引入事件组等本工程未验证的 API，避免臆造接口。
 */
#include "app_events.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "app_events";

struct app_event_bus_s {
    QueueHandle_t queue;            /* FreeRTOS 队列句柄 */
    uint32_t      overflow_count;   /* 累计溢出次数，只增不减 */
    uint32_t      seq;              /* 事件序号，总线内单调递增 */
    uint32_t      logged_overflows; /* 已打过日志的溢出批次，用于限频 */
    uint32_t      queue_length;     /* 创建时长度，仅用于日志 */
    uint32_t      default_timeout_ms; /* 创建时配置的默认发送超时，单位 ms */
    uint8_t       drop_policy;      /* APP_CFG_EVENT_DROP_* */
    uint8_t       reserved[3];      /* 显式填充 */
};

/* 关键事件不允许被丢弃策略主动移除；其余事件可在队列满时让位。 */
static uint8_t app_event_is_critical(int32_t type)
{
    return (type == EVT_SYS_ERROR ||
            type == EVT_REP_COUNTED ||
            type == EVT_SET_COMPLETE ||
            type == EVT_MODE_CHANGED) ? 1u : 0u;
}

/* 溢出日志限频：每 APP_CFG_EVENT_OVERFLOW_LOG_EVERY 次打一条，避免刷屏。 */
static void app_event_log_overflow(app_event_bus_t *bus, int32_t type, int32_t dropped)
{
    const uint32_t batch = bus->overflow_count / APP_CFG_EVENT_OVERFLOW_LOG_EVERY;
    if (batch <= bus->logged_overflows) {
        return;
    }
    bus->logged_overflows = batch;
    ESP_LOGW(TAG, "queue full (len=%u, policy=%u): dropped=%d type=%d, total overflow=%u",
             (unsigned)bus->queue_length, (unsigned)bus->drop_policy,
             (int)dropped, (int)type, (unsigned)bus->overflow_count);
}

int32_t app_events_create(const app_event_bus_config_t *cfg, app_event_bus_t **out_bus)
{
    if (out_bus == NULL) {
        return APP_EVENTS_ERR_ARG;
    }
    *out_bus = NULL;

    app_event_bus_config_t defaults;
    memset(&defaults, 0, sizeof(defaults));
    defaults.queue_length    = APP_CFG_EVENT_QUEUE_LEN;
    defaults.send_timeout_ms = APP_CFG_EVENT_SEND_TIMEOUT_MS;
    defaults.drop_policy     = (uint8_t)APP_CFG_EVENT_DEFAULT_DROP_POLICY;

    const app_event_bus_config_t *used = (cfg != NULL) ? cfg : &defaults;
    if (used->queue_length == 0u) {
        ESP_LOGE(TAG, "queue length must be greater than 0");
        return APP_EVENTS_ERR_ARG;
    }

    app_event_bus_t *bus = (app_event_bus_t *)calloc(1U, sizeof(app_event_bus_t));
    if (bus == NULL) {
        return APP_EVENTS_ERR_NO_MEM;
    }

    bus->queue = xQueueCreate(used->queue_length, sizeof(app_event_t));
    if (bus->queue == NULL) {
        free(bus);
        return APP_EVENTS_ERR_NO_MEM;
    }

    bus->queue_length        = used->queue_length;
    bus->drop_policy         = used->drop_policy;
    bus->default_timeout_ms  = used->send_timeout_ms;

    ESP_LOGI(TAG, "event bus created (len=%u, drop_policy=%u, item=%u bytes)",
             (unsigned)bus->queue_length, (unsigned)bus->drop_policy,
             (unsigned)sizeof(app_event_t));

    *out_bus = bus;
    return APP_EVENTS_OK;
}

int32_t app_events_send(app_event_bus_t *bus, const app_event_t *evt, uint32_t timeout_ms)
{
    if (bus == NULL || evt == NULL || bus->queue == NULL) {
        return APP_EVENTS_ERR_ARG;
    }

    /* 复制一份再填总线字段：不修改调用者的结构体，避免跨任务共享写冲突。 */
    app_event_t local;
    memcpy(&local, evt, sizeof(local));
    local.seq          = ++bus->seq;
    local.timestamp_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    const uint32_t effective_ms = (timeout_ms == APP_EVENTS_USE_DEFAULT_TIMEOUT)
                                      ? bus->default_timeout_ms : timeout_ms;
    const TickType_t wait_ticks = pdMS_TO_TICKS(effective_ms);
    if (xQueueSend(bus->queue, &local, wait_ticks) == pdTRUE) {
        return APP_EVENTS_OK;
    }

    /* 队列满：计数 + 限频日志 + 按策略处理。此处只在任务上下文执行。 */
    bus->overflow_count++;

    if (bus->drop_policy == APP_CFG_EVENT_DROP_OLDEST_LOW) {
        app_event_t oldest;
        /* 先窥视而不移除队首，避免「取出关键事件后放不回去」的并发窗口。 */
        if (xQueuePeek(bus->queue, &oldest, 0) == pdTRUE &&
            app_event_is_critical(oldest.type) == 0u) {
            app_event_t removed;
            if (xQueueReceive(bus->queue, &removed, 0) == pdTRUE &&
                xQueueSend(bus->queue, &local, 0) == pdTRUE) {
                app_event_log_overflow(bus, removed.type, 1);
                return APP_EVENTS_OK;
            }
        }
    }

    app_event_log_overflow(bus, local.type, 0);
    return APP_EVENTS_ERR_FULL;
}

int32_t app_events_receive(app_event_bus_t *bus, app_event_t *out_evt, uint32_t timeout_ms)
{
    if (bus == NULL || out_evt == NULL || bus->queue == NULL) {
        return APP_EVENTS_ERR_ARG;
    }
    if (xQueueReceive(bus->queue, out_evt, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return APP_EVENTS_ERR_TIMEOUT;
    }
    return APP_EVENTS_OK;
}

uint32_t app_events_overflow_count(const app_event_bus_t *bus)
{
    return (bus != NULL) ? bus->overflow_count : 0u;
}

void app_events_destroy(app_event_bus_t *bus)
{
    if (bus == NULL) {
        return;
    }
    if (bus->queue != NULL) {
        ESP_LOGI(TAG, "event bus destroyed (sent=%u, overflow=%u)",
                 (unsigned)bus->seq, (unsigned)bus->overflow_count);
        vQueueDelete(bus->queue);
    }
    free(bus);
}
