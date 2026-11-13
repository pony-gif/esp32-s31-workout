/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "usb/uvc_host.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FACTORY_UVC_STATE_IDLE = 0,
    FACTORY_UVC_STATE_STARTING,
    FACTORY_UVC_STATE_WAITING_DEVICE,
    FACTORY_UVC_STATE_STREAMING,
    FACTORY_UVC_STATE_ERROR,
} factory_uvc_state_t;

typedef struct {
    factory_uvc_state_t state;
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t pixelformat;
    uint32_t frame_count;
    char status[96];
} factory_uvc_snapshot_t;

typedef struct factory_uvc_t {
    SemaphoreHandle_t lock;
    TaskHandle_t task;
    QueueHandle_t frame_q;
    SemaphoreHandle_t connect_sem;    /*!< Given by UVC driver event callback when a camera connects. */
    SemaphoreHandle_t disconnect_sem; /*!< Given by UVC stream event callback when the camera disconnects. */

    lv_display_t *disp;
    lv_obj_t *canvas;
    void *canvas_buf;
    uint32_t canvas_width;
    uint32_t canvas_height;
    uint32_t canvas_stride;
    bool render_enabled;
    bool stop_requested;

    /* Device / stream state */
    uint8_t device_addr;
    uint8_t uvc_stream_index;
    size_t frame_info_num;
    uvc_host_stream_hdl_t stream;

    factory_uvc_state_t state;
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t pixelformat;
    uint32_t frame_count;
    char status[96];

    /* MJPEG decode scratch buffer (PSRAM, 16-byte aligned) */
    void *decode_buf;
    size_t decode_buf_size;
} factory_uvc_t;

esp_err_t factory_uvc_init(factory_uvc_t *uvc, lv_display_t *disp);
esp_err_t factory_uvc_attach_canvas(factory_uvc_t *uvc, lv_obj_t *canvas, void *canvas_buf,
                                    uint32_t canvas_width, uint32_t canvas_height, uint32_t canvas_stride);
esp_err_t factory_uvc_start(factory_uvc_t *uvc);
esp_err_t factory_uvc_stop(factory_uvc_t *uvc);
esp_err_t factory_uvc_set_render_enabled(factory_uvc_t *uvc, bool enable);
void factory_uvc_get_snapshot(factory_uvc_t *uvc, factory_uvc_snapshot_t *snapshot);
void factory_uvc_deinit(factory_uvc_t *uvc);

#ifdef __cplusplus
}
#endif
