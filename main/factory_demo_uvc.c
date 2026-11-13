/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "factory_demo_uvc.h"

#include <string.h>
#include "bsp/esp32_s31_korvo.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_common.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "factory_demo_usb_hid.h"

#define FACTORY_UVC_FRAME_QUEUE_LEN    3
#define FACTORY_UVC_TASK_STACK         (6 * 1024)
#define FACTORY_UVC_TASK_PRIORITY      6
#define FACTORY_UVC_DRIVER_STACK       4 * 1024
#define FACTORY_UVC_DRIVER_PRIORITY    7

#define FACTORY_UVC_PREVIEW_WIDTH      240
#define FACTORY_UVC_PREVIEW_HEIGHT     240
#define FACTORY_UVC_DECODE_ALIGN       16

/* Preferred / cap resolution used to pick a UVC frame format from the device
 * frame list. MJPEG is preferred because the USB port is Full-Speed and raw
 * YUY2 at high resolutions exceeds its bandwidth. */
#define FACTORY_UVC_PREFER_WIDTH       640
#define FACTORY_UVC_PREFER_HEIGHT      480
#define FACTORY_UVC_MAX_WIDTH          1280
#define FACTORY_UVC_MAX_HEIGHT         720

#define FACTORY_UVC_WAIT_STOP_TICKS    pdMS_TO_TICKS(500)
#define FACTORY_UVC_OPEN_TIMEOUT_TICKS pdMS_TO_TICKS(5000)
#define FACTORY_UVC_FRAME_WAIT_TICKS   pdMS_TO_TICKS(100)

#define UVC_DESC_DWFRAMEINTERVAL_TO_FPS(dwFrameInterval) (((dwFrameInterval) != 0) ? 10000000 / ((float)(dwFrameInterval)) : 0)

static const char *TAG = "factory_uvc";

typedef struct {
    uint32_t h_res;
    uint32_t v_res;
    float fps;
    uint32_t pixelformat;
    enum uvc_host_stream_format format;
} factory_uvc_format_choice_t;

static void factory_uvc_set_status_locked(factory_uvc_t *uvc, factory_uvc_state_t state, const char *status)
{
    uvc->state = state;
    strlcpy(uvc->status, status, sizeof(uvc->status));
}

static void factory_uvc_set_status(factory_uvc_t *uvc, factory_uvc_state_t state, const char *status)
{
    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    factory_uvc_set_status_locked(uvc, state, status);
    xSemaphoreGive(uvc->lock);
}

/* ------------------------------------------------------------------------- *
 * Pixel conversion / scaling helpers (all RGB565 little-endian, LVGL-native) *
 * ------------------------------------------------------------------------- */

static inline uint16_t factory_uvc_yuv_to_rgb565(int y, int u, int v)
{
    int r = y + ((359 * v) >> 8);
    int g = y - ((88 * u) >> 8) - ((183 * v) >> 8);
    int b = y + ((454 * u) >> 8);
    r = (r < 0) ? 0 : (r > 255) ? 255 : r;
    g = (g < 0) ? 0 : (g > 255) ? 255 : g;
    b = (b < 0) ? 0 : (b > 255) ? 255 : b;
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Scale a YUY2 source frame into the 240x240 canvas buffer.
 * A centered square region is cropped to preserve the aspect ratio. */
static void factory_uvc_scale_yuy2_to_canvas(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                                             uint8_t *dst, uint32_t dst_stride)
{
    const uint32_t crop = (src_w < src_h) ? src_w : src_h;
    const uint32_t off_x = (src_w - crop) / 2;
    const uint32_t off_y = (src_h - crop) / 2;
    const uint32_t row_bytes = src_w * 2;

    for (uint32_t y = 0; y < FACTORY_UVC_PREVIEW_HEIGHT; y++) {
        const uint32_t sy = off_y + (y * crop) / FACTORY_UVC_PREVIEW_HEIGHT;
        const uint8_t *src_row = src + sy * row_bytes;
        uint8_t *dst_row = dst + y * dst_stride;

        for (uint32_t x = 0; x < FACTORY_UVC_PREVIEW_WIDTH; x++) {
            const uint32_t sx = off_x + (x * crop) / FACTORY_UVC_PREVIEW_WIDTH;
            const uint8_t *p = src_row + sx * 2;
            const int y0 = p[0];
            const int u = p[1] - 128;
            const int y1 = p[2];
            const int v = p[3] - 128;
            uint16_t rgb;
            /* YUY2 stores two pixels per 4 bytes sharing U/V. Sample the
             * pixel nearest to sx to avoid visible chroma shift. */
            if ((sx & 1) == 0) {
                rgb = factory_uvc_yuv_to_rgb565(y0, u, v);
            } else {
                rgb = factory_uvc_yuv_to_rgb565(y1, u, v);
            }
            dst_row[x * 2]     = (uint8_t)(rgb & 0xFF);
            dst_row[x * 2 + 1] = (uint8_t)(rgb >> 8);
        }
    }
}

/* Scale a RGB565 (little-endian) source into the 240x240 canvas buffer. */
static void factory_uvc_scale_rgb565_to_canvas(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                                               uint8_t *dst, uint32_t dst_stride)
{
    const uint32_t crop = (src_w < src_h) ? src_w : src_h;
    const uint32_t off_x = (src_w - crop) / 2;
    const uint32_t off_y = (src_h - crop) / 2;
    const uint32_t row_bytes = src_w * 2;

    for (uint32_t y = 0; y < FACTORY_UVC_PREVIEW_HEIGHT; y++) {
        const uint32_t sy = off_y + (y * crop) / FACTORY_UVC_PREVIEW_HEIGHT;
        const uint8_t *src_row = src + sy * row_bytes;
        uint8_t *dst_row = dst + y * dst_stride;

        for (uint32_t x = 0; x < FACTORY_UVC_PREVIEW_WIDTH; x++) {
            const uint32_t src_off = (off_x + (x * crop) / FACTORY_UVC_PREVIEW_WIDTH) * 2;
            const uint32_t dst_off = x * 2;
            dst_row[dst_off]     = src_row[src_off];
            dst_row[dst_off + 1] = src_row[src_off + 1];
        }
    }
}


/* ------------------------------------------------------------------------- *
 * MJPEG decode (software via esp_new_jpeg) into the shared PSRAM scratch buf *
 * ------------------------------------------------------------------------- */

static esp_err_t factory_uvc_ensure_decode_buffer(factory_uvc_t *uvc, size_t needed)
{
    if (uvc->decode_buf && uvc->decode_buf_size >= needed) {
        return ESP_OK;
    }
    if (uvc->decode_buf) {
        heap_caps_free(uvc->decode_buf);
        uvc->decode_buf = NULL;
        uvc->decode_buf_size = 0;
    }
    uvc->decode_buf = heap_caps_aligned_calloc(FACTORY_UVC_DECODE_ALIGN, 1, needed,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!uvc->decode_buf) {
        ESP_LOGE(TAG, "Decode buffer alloc failed (%u bytes)", (unsigned)needed);
        return ESP_ERR_NO_MEM;
    }
    uvc->decode_buf_size = needed;
    ESP_LOGI(TAG, "Decode buffer allocated: %u bytes", (unsigned)needed);
    return ESP_OK;
}

/* Decode one MJPEG frame to RGB565 little-endian. On success *out points to
 * uvc->decode_buf (owned by the module); *out_w and *out_h carry its size. */
static esp_err_t factory_uvc_decode_mjpeg(factory_uvc_t *uvc, const uvc_host_frame_t *frame,
                                          uint8_t **out, uint32_t *out_w, uint32_t *out_h)
{
    jpeg_dec_handle_t jdec = NULL;
    jpeg_dec_io_t io = { 0 };
    jpeg_dec_header_info_t hinfo = { 0 };
    esp_err_t ret = ESP_FAIL;

    const jpeg_dec_config_t config = {
        .output_type = JPEG_PIXEL_FORMAT_RGB565_LE,
        .rotate = JPEG_ROTATE_0D,
    };
    if (jpeg_dec_open((jpeg_dec_config_t *)&config, &jdec) != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "jpeg_dec_open failed");
        return ESP_FAIL;
    }

    io.inbuf = frame->data;
    io.inbuf_len = frame->data_len;
    if (jpeg_dec_parse_header(jdec, &io, &hinfo) != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "jpeg_dec_parse_header failed (len=%u)", (unsigned)frame->data_len);
        goto out;
    }
    if (hinfo.width == 0 || hinfo.height == 0) {
        goto out;
    }

    int outbuf_len = 0;
    if (jpeg_dec_get_outbuf_len(jdec, &outbuf_len) != JPEG_ERR_OK || outbuf_len <= 0) {
        ESP_LOGW(TAG, "jpeg_dec_get_outbuf_len failed");
        goto out;
    }
    if (factory_uvc_ensure_decode_buffer(uvc, (size_t)outbuf_len) != ESP_OK) {
        goto out;
    }

    io.outbuf = uvc->decode_buf;
    if (jpeg_dec_process(jdec, &io) != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "jpeg_dec_process failed");
        goto out;
    }

    *out = uvc->decode_buf;
    *out_w = hinfo.width;
    *out_h = hinfo.height;
    ret = ESP_OK;

out:
    jpeg_dec_close(jdec);
    return ret;
}


/* ------------------------------------------------------------------------- *
 * Canvas rendering                                                           *
 * ------------------------------------------------------------------------- */

static void factory_uvc_render_frame(factory_uvc_t *uvc, const uvc_host_frame_t *frame)
{
    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    lv_obj_t *canvas = uvc->canvas;
    void *canvas_buf = uvc->canvas_buf;
    uint32_t canvas_stride = uvc->canvas_stride;
    bool render_enabled = uvc->render_enabled;
    xSemaphoreGive(uvc->lock);

    if (!canvas || !canvas_buf || !render_enabled) {
        return;
    }

    if (frame->vs_format.format == UVC_VS_FORMAT_MJPEG) {
        uint8_t *decoded = NULL;
        uint32_t dw = 0;
        uint32_t dh = 0;
        if (factory_uvc_decode_mjpeg(uvc, frame, &decoded, &dw, &dh) != ESP_OK || !decoded) {
            return;
        }
        /* Decode finished without holding the LVGL lock; scale + invalidate
         * happen quickly under the lock. */
        if (bsp_display_lock(-1)) {
            factory_uvc_scale_rgb565_to_canvas(decoded, dw, dh, (uint8_t *)canvas_buf, canvas_stride);
            lv_obj_invalidate(canvas);
            bsp_display_unlock();
        } else {
            ESP_LOGW(TAG, "Skip USB frame: LVGL lock unavailable");
        }
    } else if (frame->vs_format.format == UVC_VS_FORMAT_YUY2) {
        if (bsp_display_lock(-1)) {
            factory_uvc_scale_yuy2_to_canvas(frame->data, frame->vs_format.h_res, frame->vs_format.v_res,
                                             (uint8_t *)canvas_buf, canvas_stride);
            lv_obj_invalidate(canvas);
            bsp_display_unlock();
        } else {
            ESP_LOGW(TAG, "Skip USB frame: LVGL lock unavailable");
        }
    } else {
        ESP_LOGW(TAG, "Unsupported USB frame format: %d", (int)frame->vs_format.format);
    }
}

/* ------------------------------------------------------------------------- *
 * UVC callbacks                                                              *
 * ------------------------------------------------------------------------- */

static bool factory_uvc_frame_cb(const uvc_host_frame_t *frame, void *user_ctx)
{
    factory_uvc_t *uvc = (factory_uvc_t *)user_ctx;
    if (!uvc || !uvc->frame_q) {
        return true;
    }
    if (xQueueSendToBack(uvc->frame_q, &frame, 0) != pdTRUE) {
        /* Queue full: drop the frame (return true -> driver reuses it). */
        return true;
    }
    return false; /* Retained; must be returned with uvc_host_frame_return(). */
}

static void factory_uvc_stream_cb(const uvc_host_stream_event_data_t *event, void *user_ctx)
{
    factory_uvc_t *uvc = (factory_uvc_t *)user_ctx;

    switch (event->type) {
    case UVC_HOST_DEVICE_DISCONNECTED:
        ESP_LOGW(TAG, "USB camera disconnected");
        factory_uvc_set_status(uvc, FACTORY_UVC_STATE_WAITING_DEVICE, "USB camera disconnected");
        if (uvc && uvc->disconnect_sem) {
            xSemaphoreGive(uvc->disconnect_sem);
        }
        break;
    case UVC_HOST_TRANSFER_ERROR:
        ESP_LOGE(TAG, "USB UVC transfer error, err_no = %i", event->transfer_error.error);
        break;
    case UVC_HOST_FRAME_BUFFER_OVERFLOW:
        ESP_LOGW(TAG, "USB frame buffer overflow");
        break;
    case UVC_HOST_FRAME_BUFFER_UNDERFLOW:
        ESP_LOGW(TAG, "USB frame buffer underflow");
        break;
#ifdef UVC_HOST_SUSPEND_RESUME_API_SUPPORTED
    case UVC_HOST_DEVICE_SUSPENDED:
        ESP_LOGI(TAG, "USB camera suspended");
        break;
    case UVC_HOST_DEVICE_RESUMED:
        ESP_LOGI(TAG, "USB camera resumed");
        break;
#endif
    default:
        abort();
        break;
    }
}

static void factory_uvc_driver_cb(const uvc_host_driver_event_data_t *event, void *user_ctx)
{
    factory_uvc_t *uvc = (factory_uvc_t *)user_ctx;
    if (!uvc) {
        return;
    }

    if (event->type == UVC_HOST_DRIVER_EVENT_DEVICE_CONNECTED) {
        ESP_LOGI(TAG, "USB camera connected: addr=%d stream=%d frames=%u",
                 event->device_connected.dev_addr,
                 event->device_connected.uvc_stream_index,
                 (unsigned)event->device_connected.frame_info_num);
        xSemaphoreTake(uvc->lock, portMAX_DELAY);
        uvc->device_addr = event->device_connected.dev_addr;
        uvc->uvc_stream_index = event->device_connected.uvc_stream_index;
        uvc->frame_info_num = event->device_connected.frame_info_num;
        xSemaphoreGive(uvc->lock);
        if (uvc->connect_sem) {
            xSemaphoreGive(uvc->connect_sem);
        }
    }
}


/* ------------------------------------------------------------------------- *
 * Format selection                                                           *
 * ------------------------------------------------------------------------- */

static esp_err_t factory_uvc_choose_format(const uvc_host_frame_info_t *list, size_t size,
                                           factory_uvc_format_choice_t *choice)
{
    int best_mjpeg = -1;
    int best_yuy2 = -1;
    long best_mjpeg_score = __LONG_MAX__;
    long best_yuy2_score = __LONG_MAX__;

    for (size_t i = 0; i < size; i++) {
        if (list[i].h_res == 0 || list[i].v_res == 0) {
            continue;
        }
        if ((unsigned)list[i].h_res * list[i].v_res > FACTORY_UVC_MAX_WIDTH * FACTORY_UVC_MAX_HEIGHT) {
            continue;
        }
        const long score = labs((long)list[i].h_res - FACTORY_UVC_PREFER_WIDTH) +
                           labs((long)list[i].v_res - FACTORY_UVC_PREFER_HEIGHT);
        if (list[i].format == UVC_VS_FORMAT_MJPEG && score < best_mjpeg_score) {
            best_mjpeg_score = score;
            best_mjpeg = (int)i;
        } else if (list[i].format == UVC_VS_FORMAT_YUY2 && score < best_yuy2_score) {
            best_yuy2_score = score;
            best_yuy2 = (int)i;
        }
    }

    int idx = (best_mjpeg >= 0) ? best_mjpeg : best_yuy2;
    if (idx < 0) {
        ESP_LOGW(TAG, "No usable MJPEG/YUY2 frame format found");
        return ESP_ERR_NOT_SUPPORTED;
    }

    choice->h_res = list[idx].h_res;
    choice->v_res = list[idx].v_res;
    choice->fps = UVC_DESC_DWFRAMEINTERVAL_TO_FPS(list[idx].default_interval);
    choice->format = list[idx].format;
    choice->pixelformat = (choice->format == UVC_VS_FORMAT_MJPEG) ? 0x4745504Du : 0x32595559u; /* 'MPEG' / 'YUY2' */
    return ESP_OK;
}

/* ------------------------------------------------------------------------- *
 * Stream lifecycle                                                           *
 * ------------------------------------------------------------------------- */

static void factory_uvc_stream_task(factory_uvc_t *uvc, const factory_uvc_format_choice_t *choice)
{
    const uvc_host_stream_config_t stream_config = {
        .event_cb = factory_uvc_stream_cb,
        .frame_cb = factory_uvc_frame_cb,
        .user_ctx = uvc,
        .usb = {
            .dev_addr = uvc->device_addr,
            .vid = 0,
            .pid = 0,
            .uvc_stream_index = uvc->uvc_stream_index,
        },
        .vs_format = {
            .h_res = choice->h_res,
            .v_res = choice->v_res,
            .fps = choice->fps,
            .format = choice->format,
        },
        .advanced = {
            .number_of_frame_buffers = FACTORY_UVC_FRAME_QUEUE_LEN,
            .frame_size = 0, /* 0 -> take dwMaxVideoFrameSize from negotiation */
            .frame_heap_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
            .number_of_urbs = 3,
            .urb_size = 0,   /* 0 -> driver default (4 x MPS) */
        },
    };
    uvc_host_stream_hdl_t stream = NULL;

    factory_uvc_set_status(uvc, FACTORY_UVC_STATE_STARTING, "Opening USB camera stream...");
    esp_err_t ret = uvc_host_stream_open(&stream_config, FACTORY_UVC_OPEN_TIMEOUT_TICKS, &stream);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Open USB camera stream failed (%s)", esp_err_to_name(ret));
        factory_uvc_set_status(uvc, FACTORY_UVC_STATE_WAITING_DEVICE, "Open stream failed");
        return;
    }

    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    uvc->stream = stream;
    uvc->frame_width = choice->h_res;
    uvc->frame_height = choice->v_res;
    uvc->pixelformat = choice->pixelformat;
    xSemaphoreGive(uvc->lock);

    ESP_LOGI(TAG, "USB camera stream opened: %u x %u @ %.1f fps, format=%s",
             (unsigned)choice->h_res, (unsigned)choice->v_res, (double)choice->fps,
             (choice->format == UVC_VS_FORMAT_MJPEG) ? "MJPEG" : "YUY2");

    ret = uvc_host_stream_start(stream);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Start USB camera stream failed (%s)", esp_err_to_name(ret));
        xSemaphoreTake(uvc->lock, portMAX_DELAY);
        uvc->stream = NULL;
        xSemaphoreGive(uvc->lock);
        uvc_host_stream_close(stream);
        factory_uvc_set_status(uvc, FACTORY_UVC_STATE_WAITING_DEVICE, "Start stream failed");
        return;
    }

    factory_uvc_set_status(uvc, FACTORY_UVC_STATE_STREAMING, "USB camera streaming");
    ESP_LOGI(TAG, "USB camera streaming started");

    bool was_disconnected = false;

    while (1) {
        if (xSemaphoreTake(uvc->disconnect_sem, 0) == pdTRUE) {
            ESP_LOGW(TAG, "USB camera stream ending (disconnect)");
            was_disconnected = true;
            break;
        }
        xSemaphoreTake(uvc->lock, portMAX_DELAY);
        bool stop_requested = uvc->stop_requested;
        xSemaphoreGive(uvc->lock);
        if (stop_requested) {
            ESP_LOGI(TAG, "USB camera stream ending (stop requested)");
            break;
        }

        uvc_host_frame_t *frame = NULL;
        if (xQueueReceive(uvc->frame_q, &frame, FACTORY_UVC_FRAME_WAIT_TICKS) != pdPASS) {
            continue;
        }

        xSemaphoreTake(uvc->lock, portMAX_DELAY);
        bool stream_alive = (uvc->stream != NULL);
        xSemaphoreGive(uvc->lock);

        factory_uvc_render_frame(uvc, frame);
        if (stream_alive) {
            (void)uvc_host_frame_return(stream, frame);
        }
        xSemaphoreTake(uvc->lock, portMAX_DELAY);
        uvc->frame_count++;
        xSemaphoreGive(uvc->lock);
    }

    /* Normal stop: the device is still present, so stop the stream first to
     * pause it and stop further frame callbacks before we drain the queue.
     * On a disconnect the driver already paused the stream internally, and an
     * explicit stop here would try to talk to a gone device. */
    if (!was_disconnected) {
        (void)uvc_host_stream_stop(stream);
    }

    /* Drain any frames still queued so the driver can close the stream
     * cleanly (uvc_host_stream_close() refuses to close while frames are
     * outstanding). */
    uvc_host_frame_t *frame = NULL;
    while (xQueueReceive(uvc->frame_q, &frame, 0) == pdPASS) {
        (void)uvc_host_frame_return(stream, frame);
    }
    uvc_host_stream_close(stream);

    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    uvc->stream = NULL;
    uvc->frame_width = 0;
    uvc->frame_height = 0;
    uvc->pixelformat = 0;
    xSemaphoreGive(uvc->lock);

    factory_uvc_set_status(uvc, FACTORY_UVC_STATE_WAITING_DEVICE, "Waiting for USB camera");
}


static void factory_uvc_task(void *arg)
{
    factory_uvc_t *uvc = (factory_uvc_t *)arg;
    bool uvc_host_installed = false;

    factory_uvc_set_status(uvc, FACTORY_UVC_STATE_STARTING, "Waiting for USB host...");
    esp_err_t host_ret = factory_usb_hid_wait_usb_host_ready(pdMS_TO_TICKS(10000));
    if (host_ret == ESP_ERR_TIMEOUT) {
        ESP_LOGE(TAG, "USB host not ready within timeout (iram free=%u, psram free=%u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        factory_uvc_set_status(uvc, FACTORY_UVC_STATE_ERROR, "USB host timeout");
        goto exit_task;
    } else if (host_ret != ESP_OK) {
        ESP_LOGE(TAG, "USB host install failed (iram free=%u, psram free=%u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        factory_uvc_set_status(uvc, FACTORY_UVC_STATE_ERROR, "USB host install failed");
        goto exit_task;
    }

    ESP_LOGI(TAG, "USB host ready, installing UVC driver");
    const uvc_host_driver_config_t driver_config = {
        .driver_task_stack_size = FACTORY_UVC_DRIVER_STACK,
        .driver_task_priority = FACTORY_UVC_DRIVER_PRIORITY,
        .xCoreID = tskNO_AFFINITY,
        .create_background_task = true,
        .event_cb = factory_uvc_driver_cb,
        .user_ctx = uvc,
    };
    esp_err_t uvc_ret = uvc_host_install(&driver_config);
    if (uvc_ret != ESP_OK) {
        ESP_LOGE(TAG, "UVC driver install failed (%s), iram free=%u, psram free=%u",
                 esp_err_to_name(uvc_ret),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        factory_uvc_set_status(uvc, FACTORY_UVC_STATE_ERROR, "UVC install fail");
        goto exit_task;
    }
    uvc_host_installed = true;
    ESP_LOGI(TAG, "UVC driver installed");
    factory_uvc_set_status(uvc, FACTORY_UVC_STATE_WAITING_DEVICE, "Waiting for USB camera");

    while (1) {
        xSemaphoreTake(uvc->lock, portMAX_DELAY);
        bool stop_requested = uvc->stop_requested;
        xSemaphoreGive(uvc->lock);
        if (stop_requested) {
            break;
        }

        /* Drain stale connect tokens, then wait for a fresh connect event. */
        xSemaphoreTake(uvc->connect_sem, 0);
        if (xSemaphoreTake(uvc->connect_sem, FACTORY_UVC_WAIT_STOP_TICKS) != pdTRUE) {
            continue;
        }

        xSemaphoreTake(uvc->lock, portMAX_DELAY);
        uint8_t dev_addr = uvc->device_addr;
        uint8_t stream_index = uvc->uvc_stream_index;
        xSemaphoreGive(uvc->lock);

        size_t info_size = 0;
        if (uvc_host_get_frame_list(dev_addr, stream_index, NULL, &info_size) != ESP_OK || info_size == 0) {
            ESP_LOGW(TAG, "Failed to query UVC frame list");
            continue;
        }
        uvc_host_frame_info_t *info = heap_caps_calloc(info_size, sizeof(uvc_host_frame_info_t),
                                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!info) {
            ESP_LOGE(TAG, "Frame list alloc failed");
            continue;
        }
        size_t got = info_size;
        if (uvc_host_get_frame_list(dev_addr, stream_index, (uvc_host_frame_info_t (*)[])info, &got) != ESP_OK) {
            heap_caps_free(info);
            continue;
        }
        for (size_t i = 0; i < got; i++) {
            ESP_LOGI(TAG, "  format: %d %ux%u @%.1f fps",
                     (int)info[i].format, info[i].h_res, info[i].v_res,
                     (double)UVC_DESC_DWFRAMEINTERVAL_TO_FPS(info[i].default_interval));
        }

        factory_uvc_format_choice_t choice = { 0 };
        if (factory_uvc_choose_format(info, got, &choice) != ESP_OK) {
            heap_caps_free(info);
            continue;
        }
        heap_caps_free(info);

        factory_uvc_stream_task(uvc, &choice);
    }

exit_task:
    /* Release the UVC host driver so its tasks/buffers (registered USB host
     * client, control transfer, driver object) are freed when we exit. All
     * streams were already closed by factory_uvc_stream_task(). */
    if (uvc_host_installed) {
        esp_err_t uninstall_ret = uvc_host_uninstall();
        if (uninstall_ret != ESP_OK) {
            ESP_LOGW(TAG, "UVC driver uninstall failed (%s)", esp_err_to_name(uninstall_ret));
        }
        uvc_host_installed = false;
    }

    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    uvc->task = NULL;
    xSemaphoreGive(uvc->lock);

    /* Free the MJPEG decode scratch buffer (PSRAM) on task exit. */
    if (uvc->decode_buf) {
        heap_caps_free(uvc->decode_buf);
        uvc->decode_buf = NULL;
        uvc->decode_buf_size = 0;
    }
    ESP_LOGI(TAG, "UVC preview task exited");
    vTaskDelete(NULL);
}


/* ------------------------------------------------------------------------- *
 * Public API                                                                 *
 * ------------------------------------------------------------------------- */

esp_err_t factory_uvc_init(factory_uvc_t *uvc, lv_display_t *disp)
{
    ESP_RETURN_ON_FALSE(uvc, ESP_ERR_INVALID_ARG, TAG, "invalid UVC init arguments");

    memset(uvc, 0, sizeof(*uvc));
    uvc->lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(uvc->lock, ESP_ERR_NO_MEM, TAG, "UVC mutex alloc failed");
    uvc->frame_q = xQueueCreate(FACTORY_UVC_FRAME_QUEUE_LEN, sizeof(uvc_host_frame_t *));
    ESP_RETURN_ON_FALSE(uvc->frame_q, ESP_ERR_NO_MEM, TAG, "UVC frame queue alloc failed");
    uvc->connect_sem = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(uvc->connect_sem, ESP_ERR_NO_MEM, TAG, "UVC connect sem alloc failed");
    uvc->disconnect_sem = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(uvc->disconnect_sem, ESP_ERR_NO_MEM, TAG, "UVC disconnect sem alloc failed");

    uvc->disp = disp;
    uvc->render_enabled = true;
    factory_uvc_set_status(uvc, FACTORY_UVC_STATE_IDLE, "Ready for USB camera");

    ESP_LOGI(TAG, "UVC preview service initialized");
    return ESP_OK;
}

esp_err_t factory_uvc_attach_canvas(factory_uvc_t *uvc, lv_obj_t *canvas, void *canvas_buf,
                                    uint32_t canvas_width, uint32_t canvas_height, uint32_t canvas_stride)
{
    ESP_RETURN_ON_FALSE(uvc && canvas && canvas_buf, ESP_ERR_INVALID_ARG, TAG, "invalid UVC canvas arguments");

    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    uvc->canvas = canvas;
    uvc->canvas_buf = canvas_buf;
    uvc->canvas_width = canvas_width;
    uvc->canvas_height = canvas_height;
    uvc->canvas_stride = canvas_stride;
    xSemaphoreGive(uvc->lock);

    ESP_LOGI(TAG, "UVC canvas attached: %"PRIu32"x%"PRIu32", stride=%"PRIu32,
             canvas_width, canvas_height, canvas_stride);
    return ESP_OK;
}

esp_err_t factory_uvc_start(factory_uvc_t *uvc)
{
    ESP_RETURN_ON_FALSE(uvc, ESP_ERR_INVALID_ARG, TAG, "UVC handle is null");

    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    if (uvc->task || uvc->state == FACTORY_UVC_STATE_STARTING || uvc->state == FACTORY_UVC_STATE_STREAMING) {
        xSemaphoreGive(uvc->lock);
        return ESP_ERR_INVALID_STATE;
    }
    uvc->stop_requested = false;
    uvc->frame_count = 0;
    factory_uvc_set_status_locked(uvc, FACTORY_UVC_STATE_STARTING, "Starting USB camera service");
    xSemaphoreGive(uvc->lock);

    BaseType_t ok = xTaskCreate(factory_uvc_task, "factory_uvc", FACTORY_UVC_TASK_STACK,
                                uvc, FACTORY_UVC_TASK_PRIORITY, &uvc->task);
    if (ok != pdPASS) {
        xSemaphoreTake(uvc->lock, portMAX_DELAY);
        factory_uvc_set_status_locked(uvc, FACTORY_UVC_STATE_ERROR, "UVC task create failed");
        uvc->task = NULL;
        xSemaphoreGive(uvc->lock);
        ESP_LOGE(TAG, "UVC task create failed");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "UVC preview requested");
    return ESP_OK;
}

esp_err_t factory_uvc_stop(factory_uvc_t *uvc)
{
    ESP_RETURN_ON_FALSE(uvc, ESP_ERR_INVALID_ARG, TAG, "UVC handle is null");

    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    if (!uvc->task) {
        xSemaphoreGive(uvc->lock);
        return ESP_OK;
    }
    uvc->stop_requested = true;
    xSemaphoreGive(uvc->lock);

    ESP_LOGI(TAG, "UVC stop requested");
    return ESP_OK;
}


esp_err_t factory_uvc_set_render_enabled(factory_uvc_t *uvc, bool enable)
{
    ESP_RETURN_ON_FALSE(uvc, ESP_ERR_INVALID_ARG, TAG, "UVC handle is null");

    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    uvc->render_enabled = enable;
    xSemaphoreGive(uvc->lock);
    ESP_LOGI(TAG, "UVC rendering %s", enable ? "enabled" : "disabled");
    return ESP_OK;
}

void factory_uvc_get_snapshot(factory_uvc_t *uvc, factory_uvc_snapshot_t *snapshot)
{
    if (!uvc || !snapshot) {
        return;
    }

    xSemaphoreTake(uvc->lock, portMAX_DELAY);
    snapshot->state = uvc->state;
    snapshot->frame_width = uvc->frame_width;
    snapshot->frame_height = uvc->frame_height;
    snapshot->pixelformat = uvc->pixelformat;
    snapshot->frame_count = uvc->frame_count;
    strlcpy(snapshot->status, uvc->status, sizeof(snapshot->status));
    xSemaphoreGive(uvc->lock);
}

void factory_uvc_deinit(factory_uvc_t *uvc)
{
    if (!uvc) {
        return;
    }

    /* Ask the preview task to stop and wait for it to exit. The task frees the
     * UVC host driver (uvc_host_uninstall), its decode buffer, and deletes
     * itself. */
    factory_uvc_stop(uvc);
    for (int i = 0; i < 100 && uvc->task; i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (uvc->decode_buf) {
        heap_caps_free(uvc->decode_buf);
        uvc->decode_buf = NULL;
        uvc->decode_buf_size = 0;
    }
    if (uvc->frame_q) {
        vQueueDelete(uvc->frame_q);
        uvc->frame_q = NULL;
    }
    if (uvc->connect_sem) {
        vSemaphoreDelete(uvc->connect_sem);
        uvc->connect_sem = NULL;
    }
    if (uvc->disconnect_sem) {
        vSemaphoreDelete(uvc->disconnect_sem);
        uvc->disconnect_sem = NULL;
    }
    if (uvc->lock) {
        vSemaphoreDelete(uvc->lock);
        uvc->lock = NULL;
    }
    ESP_LOGI(TAG, "UVC preview service deinitialized");
}

