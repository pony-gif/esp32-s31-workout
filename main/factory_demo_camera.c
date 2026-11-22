/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "factory_demo_camera.h"

#include <inttypes.h>
#include <string.h>
#include "app_config.h"
#include "bsp/esp32_s31_korvo.h"
#include "esp_heap_caps.h"
#include "esp_check.h"
#include "esp_log.h"
#include "factory_demo_isp_dump.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#if defined(CONFIG_CAMERA_OV3660_DVP_RGB565_BE_240X240_24FPS)
#define FACTORY_CAMERA_SENSOR_WIDTH       240
#define FACTORY_CAMERA_SENSOR_HEIGHT      240
#define FACTORY_CAMERA_PREVIEW_DIRECT     1
#else
#define FACTORY_CAMERA_SENSOR_WIDTH       640
#define FACTORY_CAMERA_SENSOR_HEIGHT      480
#define FACTORY_CAMERA_PREVIEW_DIRECT     0
#endif

#define FACTORY_CAMERA_PREVIEW_WIDTH      240
#define FACTORY_CAMERA_PREVIEW_HEIGHT     240
#define FACTORY_CAMERA_PREVIEW_CROP_SIZE  480
#define FACTORY_CAMERA_TASK_STACK         8192
#define FACTORY_CAMERA_TASK_PRIORITY      6
#define FACTORY_CAMERA_PPA_ALIGNMENT      64

static const char *TAG = "factory_camera";

static void factory_camera_set_status_locked(factory_camera_t *camera, factory_camera_state_t state, const char *status)
{
    camera->state = state;
    strlcpy(camera->status, status, sizeof(camera->status));
}

static void factory_camera_set_status(factory_camera_t *camera, factory_camera_state_t state, const char *status)
{
    xSemaphoreTake(camera->lock, portMAX_DELAY);
    factory_camera_set_status_locked(camera, state, status);
    xSemaphoreGive(camera->lock);
}

static esp_err_t factory_camera_register_ppa(factory_camera_t *camera)
{
    if (camera->ppa_srm) {
        return ESP_OK;
    }

    const ppa_client_config_t ppa_config = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
    };
    ESP_RETURN_ON_ERROR(ppa_register_client(&ppa_config, &camera->ppa_srm), TAG, "register PPA SRM client failed");
    ESP_LOGI(TAG, "PPA SRM client registered");
    return ESP_OK;
}

static esp_err_t factory_camera_alloc_buffers(factory_camera_t *camera)
{
    const size_t source_size = FACTORY_CAMERA_SENSOR_WIDTH * FACTORY_CAMERA_SENSOR_HEIGHT * sizeof(uint16_t);
    const size_t preview_size = FACTORY_CAMERA_PREVIEW_WIDTH * FACTORY_CAMERA_PREVIEW_HEIGHT * sizeof(uint16_t);

    if (FACTORY_CAMERA_PREVIEW_DIRECT) {
        /* DIRECT 预览把 sensor 帧直接画到 canvas，本来不需要 source_buf。
         * 但姿态推理与健身 UI 的视频取帧都依赖一份 native RGB565LE 快照，
         * 因此这里仍分配 source_buf（不分配 PPA 专用的 preview_buf）。 */
        if (!camera->source_buf) {
            camera->source_buf = heap_caps_aligned_calloc(FACTORY_CAMERA_PPA_ALIGNMENT, 1, source_size,
                                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            ESP_RETURN_ON_FALSE(camera->source_buf, ESP_ERR_NO_MEM, TAG,
                                "alloc native snapshot buffer failed");
        }
        return ESP_OK;
    }

    if (!camera->source_buf) {
        camera->source_buf = heap_caps_aligned_calloc(FACTORY_CAMERA_PPA_ALIGNMENT, 1, source_size,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_RETURN_ON_FALSE(camera->source_buf, ESP_ERR_NO_MEM, TAG, "alloc native source buffer failed");
    }
    if (!camera->preview_buf) {
        camera->preview_buf = heap_caps_aligned_calloc(FACTORY_CAMERA_PPA_ALIGNMENT, 1, preview_size,
                                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_RETURN_ON_FALSE(camera->preview_buf, ESP_ERR_NO_MEM, TAG, "alloc preview PPA buffer failed");
    }
    return ESP_OK;
}

static void factory_camera_free_buffers(factory_camera_t *camera)
{
    if (camera->source_buf) {
        heap_caps_free(camera->source_buf);
        camera->source_buf = NULL;
    }
    if (camera->preview_buf) {
        heap_caps_free(camera->preview_buf);
        camera->preview_buf = NULL;
    }
}

static inline void factory_camera_write_rgb565_pixel(uint8_t *dst, const uint8_t *src, bool swap_bytes);

static void factory_camera_copy_preview_to_canvas(uint8_t *dst, uint32_t dst_stride,
                                                  const uint8_t *src, bool swap_bytes)
{
    const size_t row_bytes = FACTORY_CAMERA_PREVIEW_WIDTH * sizeof(uint16_t);

    for (uint32_t y = 0; y < FACTORY_CAMERA_PREVIEW_HEIGHT; y++) {
        uint8_t *dst_row = dst + y * dst_stride;
        const uint8_t *src_row = src + y * row_bytes;

        if (!swap_bytes) {
            memcpy(dst_row, src_row, row_bytes);
            continue;
        }

        for (uint32_t x = 0; x < FACTORY_CAMERA_PREVIEW_WIDTH; x++) {
            const uint8_t *src_pixel = src_row + x * sizeof(uint16_t);
            uint8_t *dst_pixel = dst_row + x * sizeof(uint16_t);
            factory_camera_write_rgb565_pixel(dst_pixel, src_pixel, true);
        }
    }
}

static inline void factory_camera_write_rgb565_pixel(uint8_t *dst, const uint8_t *src, bool swap_bytes)
{
    if (swap_bytes) {
        dst[0] = src[1];
        dst[1] = src[0];
    } else {
        dst[0] = src[0];
        dst[1] = src[1];
    }
}

static void factory_camera_pack_rgb565_be_to_native(uint8_t *dst, const uint8_t *src,
                                                    uint32_t src_stride, uint32_t width,
                                                    uint32_t height)
{
    const size_t row_bytes = width * sizeof(uint16_t);

    for (uint32_t y = 0; y < height; y++) {
        uint8_t *dst_row = dst + y * row_bytes;
        const uint8_t *src_row = src + y * src_stride;

        for (uint32_t x = 0; x < width; x++) {
            dst_row[x * sizeof(uint16_t)] = src_row[x * sizeof(uint16_t) + 1];
            dst_row[x * sizeof(uint16_t) + 1] = src_row[x * sizeof(uint16_t)];
        }
    }
}

static void factory_camera_scale_preview_software(uint8_t *dst, uint32_t dst_stride,
                                                  const uint8_t *src, uint32_t src_stride,
                                                  bool swap_bytes)
{
    const uint32_t crop_x = (FACTORY_CAMERA_SENSOR_WIDTH - FACTORY_CAMERA_PREVIEW_CROP_SIZE) / 2;

    for (uint32_t y = 0; y < FACTORY_CAMERA_PREVIEW_HEIGHT; y++) {
        uint8_t *dst_row = dst + y * dst_stride;
        const uint32_t src_y = FACTORY_CAMERA_PREVIEW_CROP_SIZE - 1 -
                               (y * FACTORY_CAMERA_PREVIEW_CROP_SIZE / FACTORY_CAMERA_PREVIEW_HEIGHT);

        for (uint32_t x = 0; x < FACTORY_CAMERA_PREVIEW_WIDTH; x++) {
            const uint32_t src_x = crop_x + FACTORY_CAMERA_PREVIEW_CROP_SIZE - 1 -
                                   (x * FACTORY_CAMERA_PREVIEW_CROP_SIZE / FACTORY_CAMERA_PREVIEW_WIDTH);
            const uint8_t *src_pixel = src + src_y * src_stride + src_x * sizeof(uint16_t);
            uint8_t *dst_pixel = dst_row + x * sizeof(uint16_t);
            factory_camera_write_rgb565_pixel(dst_pixel, src_pixel, swap_bytes);
        }
    }
}

static bool factory_camera_canvas_supports_direct_ppa(uint32_t canvas_stride)
{
    return canvas_stride == FACTORY_CAMERA_PREVIEW_WIDTH * sizeof(uint16_t);
}

static bool factory_camera_frame_matches_preview(const bsp_camera_format_t *format)
{
    return format &&
           format->width == FACTORY_CAMERA_PREVIEW_WIDTH &&
           format->height == FACTORY_CAMERA_PREVIEW_HEIGHT;
}

static void factory_camera_copy_direct_preview_to_canvas(uint8_t *dst, uint32_t dst_stride,
                                                         const uint8_t *src, uint32_t src_stride,
                                                         bool swap_bytes)
{
    for (uint32_t y = 0; y < FACTORY_CAMERA_PREVIEW_HEIGHT; y++) {
        uint8_t *dst_row = dst + y * dst_stride;
        const uint32_t src_y = FACTORY_CAMERA_PREVIEW_HEIGHT - 1 - y;
        const uint8_t *src_row = src + src_y * src_stride;

        for (uint32_t x = 0; x < FACTORY_CAMERA_PREVIEW_WIDTH; x++) {
            const uint32_t src_x = FACTORY_CAMERA_PREVIEW_WIDTH - 1 - x;
            const uint8_t *src_pixel = src_row + src_x * sizeof(uint16_t);
            uint8_t *dst_pixel = dst_row + x * sizeof(uint16_t);
            factory_camera_write_rgb565_pixel(dst_pixel, src_pixel, swap_bytes);
        }
    }
}

/* DIRECT 预览不经过 source_buf。这里额外存一份紧凑的 W*H*2 快照，供
 * pose_model 推理和健身 UI 视频取帧共用（保证画面与骨架同一帧）。
 *
 * 朝向很关键：模块是镜像安装的，sensor 原始帧左右相反。以前这里照搬屏幕
 * 预览的 180°（行、列都倒序），结果给模型的快照是上下颠倒的——模型只能认
 * 出倒立的人。现在改成只做水平镜像（列倒序、行不倒序），让 source_buf 直接
 * 是正立画面；UI 显示层也不再翻转（APP_CFG_UI_VIDEO_FLIP_V=0），三者统一。
 * 屏幕主屏预览的 180° 走另一条独立路径，不受影响。
 *
 * 在 camera->lock 内写，与 factory_camera_copy_frame() 的锁内读互斥。 */
static void factory_camera_store_direct_snapshot(factory_camera_t *camera,
                                                 const uint8_t *src, uint32_t src_stride,
                                                 uint32_t width, uint32_t height,
                                                 bool swap_bytes)
{
    if (!camera || !camera->source_buf || !src || src_stride == 0u ||
        width != FACTORY_CAMERA_PREVIEW_WIDTH || height != FACTORY_CAMERA_PREVIEW_HEIGHT) {
        return;
    }
    uint8_t *dst = (uint8_t *)camera->source_buf;
    const uint32_t dst_stride = width * (uint32_t)sizeof(uint16_t);

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    for (uint32_t y = 0u; y < height; ++y) {
        uint8_t *dst_row = dst + y * dst_stride;
        /* 只水平镜像：列倒序、行正序 -> 输出正立画面，供模型识别。 */
        const uint8_t *src_row = src + y * src_stride;
        for (uint32_t x = 0u; x < width; ++x) {
            const uint8_t *src_pixel = src_row + (width - 1u - x) * sizeof(uint16_t);
            factory_camera_write_rgb565_pixel(dst_row + x * sizeof(uint16_t), src_pixel, swap_bytes);
        }
    }
    camera->frame_width = width;
    camera->frame_height = height;
    xSemaphoreGive(camera->lock);
}

#if APP_CFG_CAMERA_PPA_ENABLE
/* 无锁版软件快照：逐像素水平镜像+字节交换，与 store_direct_snapshot 一致，
 * 但不取 camera->lock，供已持锁的 PPA 回退路径调用，避免锁内重入死锁。 */
static void factory_camera_store_snapshot_locked(factory_camera_t *camera,
                                                 const uint8_t *src, uint32_t src_stride,
                                                 uint32_t width, uint32_t height,
                                                 bool swap_bytes)
{
    if (!camera || !camera->source_buf || !src || src_stride == 0u ||
        width != FACTORY_CAMERA_PREVIEW_WIDTH || height != FACTORY_CAMERA_PREVIEW_HEIGHT) {
        return;
    }
    uint8_t *dst = (uint8_t *)camera->source_buf;
    const uint32_t dst_stride = width * (uint32_t)sizeof(uint16_t);

    for (uint32_t y = 0u; y < height; ++y) {
        uint8_t *dst_row = dst + y * dst_stride;
        const uint8_t *src_row = src + y * src_stride;
        for (uint32_t x = 0u; x < width; ++x) {
            const uint8_t *src_pixel = src_row + (width - 1u - x) * sizeof(uint16_t);
            factory_camera_write_rgb565_pixel(dst_row + x * sizeof(uint16_t), src_pixel, swap_bytes);
        }
    }
    camera->frame_width = width;
    camera->frame_height = height;
}

/* PPA 硬件快照：水平镜像(mirror_x) + 字节序转换(byte_swap)，输出到 source_buf，
 * 与软件快照逐像素等价，供模型/UI 取正立画面。调用方须持有 camera->lock。 */
static esp_err_t factory_camera_snapshot_ppa(factory_camera_t *camera, const void *src)
{
    const uint32_t w = FACTORY_CAMERA_PREVIEW_WIDTH;
    const uint32_t h = FACTORY_CAMERA_PREVIEW_HEIGHT;
    ppa_srm_oper_config_t srm_config = {
        .in = {
            .buffer = src,
            .pic_w = w,
            .pic_h = h,
            .block_w = w,
            .block_h = h,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = camera->source_buf,
            .buffer_size = (size_t)w * h * sizeof(uint16_t),
            .pic_w = w,
            .pic_h = h,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mirror_x = true,
        .byte_swap = true,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    esp_err_t ret = ppa_do_scale_rotate_mirror(camera->ppa_srm, &srm_config);
    if (ret == ESP_OK) {
        camera->frame_width = w;
        camera->frame_height = h;
    }
    return ret;
}
#endif /* APP_CFG_CAMERA_PPA_ENABLE */

static esp_err_t factory_camera_ppa_srm(factory_camera_t *camera,
                                        const void *src,
                                        uint32_t src_w,
                                        uint32_t src_h,
                                        uint32_t block_w,
                                        uint32_t block_h,
                                        uint32_t block_offset_x,
                                        uint32_t block_offset_y,
                                        void *dst,
                                        size_t dst_size,
                                        uint32_t dst_w,
                                        uint32_t dst_h,
                                        uint32_t dst_offset_x,
                                        uint32_t dst_offset_y,
                                        float scale_x,
                                        float scale_y)
{
    ppa_srm_oper_config_t srm_config = {
        .in = {
            .buffer = src,
            .pic_w = src_w,
            .pic_h = src_h,
            .block_w = block_w,
            .block_h = block_h,
            .block_offset_x = block_offset_x,
            .block_offset_y = block_offset_y,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = dst,
            .buffer_size = dst_size,
            .pic_w = dst_w,
            .pic_h = dst_h,
            .block_offset_x = dst_offset_x,
            .block_offset_y = dst_offset_y,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_180,
        .scale_x = scale_x,
        .scale_y = scale_y,
        .byte_swap = false,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };

    return ppa_do_scale_rotate_mirror(camera->ppa_srm, &srm_config);
}

static void factory_camera_render_preview(factory_camera_t *camera,
                                          const bsp_camera_format_t *format,
                                          const bsp_camera_frame_t *frame,
                                          lv_obj_t *canvas,
                                          void *canvas_buf,
                                          uint32_t canvas_stride)
{
    const size_t preview_size = FACTORY_CAMERA_PREVIEW_WIDTH * FACTORY_CAMERA_PREVIEW_HEIGHT * sizeof(uint16_t);
    uint32_t src_stride = format->bytesperline ? format->bytesperline : format->width * sizeof(uint16_t);
    uint32_t src_offset_x = (format->width > FACTORY_CAMERA_PREVIEW_CROP_SIZE) ?
                            (format->width - FACTORY_CAMERA_PREVIEW_CROP_SIZE) / 2 : 0;
    const uint8_t *src = (const uint8_t *)frame->data;

    if (src_stride != format->width * sizeof(uint16_t)) {
        if (bsp_display_lock(-1)) {
            factory_camera_scale_preview_software((uint8_t *)canvas_buf, canvas_stride, src, src_stride, true);
            lv_obj_invalidate(canvas);
            bsp_display_unlock();
        } else {
            ESP_LOGW(TAG, "Skip camera preview because LVGL lock is unavailable");
        }
        return;
    }

    if (factory_camera_canvas_supports_direct_ppa(canvas_stride)) {
        if (bsp_display_lock(-1)) {
            esp_err_t ret = factory_camera_ppa_srm(camera, src, format->width, format->height,
                                                  FACTORY_CAMERA_PREVIEW_CROP_SIZE,
                                                  FACTORY_CAMERA_PREVIEW_CROP_SIZE,
                                                  src_offset_x, 0,
                                                  canvas_buf,
                                                  canvas_stride * FACTORY_CAMERA_PREVIEW_HEIGHT,
                                                  FACTORY_CAMERA_PREVIEW_WIDTH,
                                                  FACTORY_CAMERA_PREVIEW_HEIGHT,
                                                  0, 0,
                                                  0.5f, 0.5f);
            if (ret == ESP_OK) {
                lv_obj_invalidate(canvas);
            } else {
                ESP_LOGW(TAG, "PPA preview direct canvas scale failed (%s)", esp_err_to_name(ret));
            }
            bsp_display_unlock();
        } else {
            ESP_LOGW(TAG, "Skip camera preview because LVGL lock is unavailable");
        }
        return;
    }

    esp_err_t ret = factory_camera_ppa_srm(camera, src, format->width, format->height,
                                          FACTORY_CAMERA_PREVIEW_CROP_SIZE,
                                          FACTORY_CAMERA_PREVIEW_CROP_SIZE,
                                          src_offset_x, 0,
                                          camera->preview_buf, preview_size,
                                          FACTORY_CAMERA_PREVIEW_WIDTH,
                                          FACTORY_CAMERA_PREVIEW_HEIGHT,
                                          0, 0,
                                          0.5f, 0.5f);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "PPA preview scale failed (%s)", esp_err_to_name(ret));
        return;
    }

    if (bsp_display_lock(-1)) {
        factory_camera_copy_preview_to_canvas((uint8_t *)canvas_buf, canvas_stride,
                                              (const uint8_t *)camera->preview_buf, false);
        lv_obj_invalidate(canvas);
        bsp_display_unlock();
    } else {
        ESP_LOGW(TAG, "Skip camera preview because LVGL lock is unavailable");
    }
}

static void factory_camera_render_preview_direct(const bsp_camera_format_t *format,
                                                 const bsp_camera_frame_t *frame,
                                                 lv_obj_t *canvas,
                                                 void *canvas_buf,
                                                 uint32_t canvas_stride)
{
    if (!factory_camera_frame_matches_preview(format)) {
        ESP_LOGW(TAG, "Direct camera preview requires %"PRIu32"x%"PRIu32", got %"PRIu32"x%"PRIu32,
                 (uint32_t)FACTORY_CAMERA_PREVIEW_WIDTH,
                 (uint32_t)FACTORY_CAMERA_PREVIEW_HEIGHT,
                 format ? format->width : 0,
                 format ? format->height : 0);
        return;
    }

    const uint32_t src_stride = format->bytesperline ? format->bytesperline : format->width * sizeof(uint16_t);
    if (bsp_display_lock(-1)) {
        factory_camera_copy_direct_preview_to_canvas((uint8_t *)canvas_buf, canvas_stride,
                                                     (const uint8_t *)frame->data, src_stride, true);
        lv_obj_invalidate(canvas);
        bsp_display_unlock();
    } else {
        ESP_LOGW(TAG, "Skip camera preview because LVGL lock is unavailable");
    }
}

static void factory_camera_task(void *arg)
{
    factory_camera_t *camera = (factory_camera_t *)arg;
    bsp_camera_t *bsp_camera = NULL;
    bsp_camera_format_t format = {0};
    bool stream_started = false;
    esp_err_t ret = ESP_OK;

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    factory_camera_set_status_locked(camera, FACTORY_CAMERA_STATE_STARTING, "Opening DVP camera...");
    xSemaphoreGive(camera->lock);

    const bsp_camera_config_t config = {
        .width = FACTORY_CAMERA_SENSOR_WIDTH,
        .height = FACTORY_CAMERA_SENSOR_HEIGHT,
        .pixel_format = BSP_CAMERA_PIXEL_FORMAT_RGB565_BE,
        .xclk_freq_hz = BSP_CAMERA_DEFAULT_XCLK_FREQ_HZ,
    };

#if APP_CFG_CAMERA_PPA_ENABLE
    /* PPA 注册失败不中止预览：快照自动回退软件逐像素。 */
    ret = factory_camera_register_ppa(camera);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "PPA SRM registration failed, snapshot falls back to software");
        ret = ESP_OK;
    }
#endif
    ret = factory_camera_alloc_buffers(camera);
    if (ret != ESP_OK) {
        goto cleanup;
    }

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    bsp_camera = (bsp_camera_t *)camera->bsp_camera;
    xSemaphoreGive(camera->lock);
    if (!bsp_camera) {
        ret = bsp_camera_open(&config, &bsp_camera);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Open BSP camera failed (%s)", esp_err_to_name(ret));
            goto cleanup;
        }
        xSemaphoreTake(camera->lock, portMAX_DELAY);
        camera->bsp_camera = bsp_camera;
        xSemaphoreGive(camera->lock);
    }

    ret = bsp_camera_get_format(bsp_camera, &format);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Get BSP camera format failed (%s)", esp_err_to_name(ret));
        goto cleanup;
    }
    ESP_LOGI(TAG, "BSP camera format: %"PRIu32"x%"PRIu32", fourcc=%c%c%c%c, stride=%"PRIu32", size=%"PRIu32,
             format.width,
             format.height,
             (char)(format.pixelformat & 0xff),
             (char)((format.pixelformat >> 8) & 0xff),
             (char)((format.pixelformat >> 16) & 0xff),
             (char)((format.pixelformat >> 24) & 0xff),
             format.bytesperline,
             format.sizeimage);
    ESP_LOGI(TAG, "Camera frame byte order: %s", config.pixel_format == BSP_CAMERA_PIXEL_FORMAT_RGB565_BE ?
             "big-endian RGB565" : "native RGB565");
    if (format.bytesperline && format.bytesperline != format.width * sizeof(uint16_t)) {
        ESP_LOGW(TAG, "Camera RGB565 source uses stride=%"PRIu32"; pack rows before PPA",
                 format.bytesperline);
    }

    /* OV3660 初始化表已由 bsp_camera_open() 的 S_FMT 写入、且尚未开始出流，
     * 此时读回的是 sensor 的静态 ISP 配置（INIT snapshot），移植到别家 OV3660
     * 模组以这一份为准。默认不自动 dump（会刷几十行日志），需要时把
     * APP_CFG_ISP_DUMP_AUTO 改 1，或用主界面 "ISP" 按钮按需触发。 */
#if APP_CFG_ISP_DUMP_AUTO
    factory_isp_dump_log(FACTORY_ISP_DUMP_STAGE_INIT);
#endif

    ret = bsp_camera_start(bsp_camera);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Start BSP camera failed (%s)", esp_err_to_name(ret));
        goto cleanup;
    }
    stream_started = true;

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    camera->frame_width = format.width;
    camera->frame_height = format.height;
    camera->pixelformat = format.pixelformat;
    factory_camera_set_status_locked(camera, FACTORY_CAMERA_STATE_PREVIEW, "DVP camera running");
    xSemaphoreGive(camera->lock);

    while (1) {
        xSemaphoreTake(camera->lock, portMAX_DELAY);
        bool stop_requested = camera->stop_requested;
        lv_obj_t *canvas = camera->canvas;
        void *canvas_buf = camera->canvas_buf;
        uint32_t canvas_stride = camera->canvas_stride;
        bool render_enabled = camera->render_enabled;
        xSemaphoreGive(camera->lock);
        if (stop_requested) {
            break;
        }

        static bool s_dqbuf_logged = false;
        if (!s_dqbuf_logged) {
            ESP_LOGI(TAG, "Waiting for first DVP frame...");
            s_dqbuf_logged = true;
        }

        bsp_camera_frame_t frame = {0};
        ret = bsp_camera_get_frame(bsp_camera, &frame);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Get BSP camera frame failed (%s)", esp_err_to_name(ret));
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        static bool s_first_frame_logged = false;
        if (!s_first_frame_logged) {
            ESP_LOGI(TAG, "First frame: data=%p size=%zu", frame.data, frame.size);
            s_first_frame_logged = true;
            /* 出流后的运行值（AEC/AWB 由 sensor 内部更新）：与 [INIT] 快照对比，
             * 可用于判断别家模组在同一场景下的曝光/白平衡是否收敛到同一区间。
             * 默认静默，见 APP_CFG_ISP_DUMP_AUTO。 */
#if APP_CFG_ISP_DUMP_AUTO
            factory_isp_dump_log(FACTORY_ISP_DUMP_STAGE_STREAMING);
#endif
        }

        const bool render_preview = render_enabled && canvas && canvas_buf;
        const size_t native_frame_size = format.width * format.height * sizeof(uint16_t);
        const bool frame_usable = frame.data &&
                                  (frame.size == 0 || frame.size >= native_frame_size);

        /* 与预览渲染解耦：即便 render_enabled 被关掉，姿态推理与健身 UI
         * 仍能取到和屏幕方向一致的 native RGB565LE 帧快照。 */
#if FACTORY_CAMERA_PREVIEW_DIRECT
        if (frame_usable) {
            const uint32_t frame_src_stride = format.bytesperline
                                                  ? format.bytesperline
                                                  : (uint32_t)(format.width * sizeof(uint16_t));
            const bool frame_swap_bytes = (config.pixel_format == BSP_CAMERA_PIXEL_FORMAT_RGB565_BE);
#if APP_CFG_CAMERA_PPA_ENABLE
            if (camera->ppa_srm && format.bytesperline == 0u && frame_swap_bytes) {
                /* PPA 要求源为紧凑 RGB565（stride=width*2）且需字节交换（BE），
                 * 否则回退软件。 */
                xSemaphoreTake(camera->lock, portMAX_DELAY);
                esp_err_t snap_ret = factory_camera_snapshot_ppa(camera, frame.data);
                if (snap_ret != ESP_OK) {
                    ESP_LOGW(TAG, "Snapshot PPA failed (%s), fallback software",
                             esp_err_to_name(snap_ret));
                    factory_camera_store_snapshot_locked(camera, (const uint8_t *)frame.data,
                                                         frame_src_stride, format.width, format.height,
                                                         frame_swap_bytes);
                }
                xSemaphoreGive(camera->lock);
            } else
#endif
            {
                factory_camera_store_direct_snapshot(camera, (const uint8_t *)frame.data,
                                                    frame_src_stride, format.width, format.height,
                                                    frame_swap_bytes);
            }
        }
#endif

        if (render_preview && frame_usable) {
            if (FACTORY_CAMERA_PREVIEW_DIRECT && render_preview) {
                factory_camera_render_preview_direct(&format, &frame, canvas, canvas_buf, canvas_stride);
            } else {
                if (!camera->source_buf) {
                    ESP_LOGW(TAG, "Skip camera frame because native source buffer is unavailable");
                    goto return_frame;
                }
                bsp_camera_format_t native_format = format;
                native_format.bytesperline = format.width * sizeof(uint16_t);
                native_format.sizeimage = native_frame_size;
                const uint32_t src_stride = format.bytesperline ? format.bytesperline : format.width * sizeof(uint16_t);
                factory_camera_pack_rgb565_be_to_native((uint8_t *)camera->source_buf,
                                                        (const uint8_t *)frame.data,
                                                        src_stride, format.width, format.height);
                bsp_camera_frame_t native_frame = frame;
                native_frame.data = camera->source_buf;
                native_frame.size = native_frame_size;

                factory_camera_render_preview(camera, &native_format, &native_frame, canvas, canvas_buf, canvas_stride);
            }
        }

return_frame:
        ret = bsp_camera_return_frame(bsp_camera, &frame);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Return BSP camera frame failed (%s)", esp_err_to_name(ret));
        }

        xSemaphoreTake(camera->lock, portMAX_DELAY);
        camera->frame_count++;
        xSemaphoreGive(camera->lock);
    }

    ret = ESP_OK;

cleanup:
    if (stream_started) {
        esp_err_t stop_ret = bsp_camera_stop(bsp_camera);
        if (stop_ret != ESP_OK) {
            ESP_LOGW(TAG, "Stop BSP camera failed (%s)", esp_err_to_name(stop_ret));
        }
    }
    /* Fully release the camera device so the next preview start re-opens it from
     * scratch. Reusing the same handle across stop/start cycles can leave the
     * sensor without frames (esp-video STREAMOFF/STREAMON alone is not enough to
     * restart the DMA/sensor pipeline). */
    if (bsp_camera) {
        esp_err_t close_ret = bsp_camera_close(bsp_camera);
        if (close_ret != ESP_OK) {
            ESP_LOGW(TAG, "Close BSP camera failed (%s)", esp_err_to_name(close_ret));
        }
    }
    xSemaphoreTake(camera->lock, portMAX_DELAY);
    camera->bsp_camera = NULL;
    camera->stop_requested = false;
    if (ret == ESP_OK) {
        factory_camera_set_status_locked(camera, FACTORY_CAMERA_STATE_IDLE, "Ready for DVP camera");
    } else {
        factory_camera_set_status_locked(camera, FACTORY_CAMERA_STATE_ERROR, "DVP camera failed");
    }
    camera->task = NULL;
    xSemaphoreGive(camera->lock);

    if (camera->ppa_srm) {
        esp_err_t ppa_ret = ppa_unregister_client(camera->ppa_srm);
        if (ppa_ret != ESP_OK) {
            ESP_LOGW(TAG, "Unregister PPA SRM client failed (%s)", esp_err_to_name(ppa_ret));
        }
        camera->ppa_srm = NULL;
    }
    factory_camera_free_buffers(camera);

    vTaskDelete(NULL);
}

esp_err_t factory_camera_init(factory_camera_t *camera, lv_display_t *disp)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "invalid camera init arguments");

    memset(camera, 0, sizeof(*camera));
    camera->lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(camera->lock, ESP_ERR_NO_MEM, TAG, "camera mutex alloc failed");
    camera->disp = disp;
    camera->render_enabled = true;
    factory_camera_set_status(camera, FACTORY_CAMERA_STATE_IDLE, "Ready for DVP camera");

    ESP_LOGI(TAG, "Camera preview service initialized");
    return ESP_OK;
}

esp_err_t factory_camera_attach_canvas(factory_camera_t *camera, lv_obj_t *canvas, void *canvas_buf,
                                       uint32_t canvas_width, uint32_t canvas_height, uint32_t canvas_stride)
{
    ESP_RETURN_ON_FALSE(camera && canvas && canvas_buf, ESP_ERR_INVALID_ARG, TAG, "invalid camera canvas arguments");

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    camera->canvas = canvas;
    camera->canvas_buf = canvas_buf;
    camera->canvas_width = canvas_width;
    camera->canvas_height = canvas_height;
    camera->canvas_stride = canvas_stride;
    xSemaphoreGive(camera->lock);

    ESP_LOGI(TAG, "Camera canvas attached: %"PRIu32"x%"PRIu32", stride=%"PRIu32,
             canvas_width, canvas_height, canvas_stride);
    return ESP_OK;
}

esp_err_t factory_camera_start_preview(factory_camera_t *camera)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "camera handle is null");

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    if (camera->task || camera->state == FACTORY_CAMERA_STATE_STARTING || camera->state == FACTORY_CAMERA_STATE_PREVIEW) {
        xSemaphoreGive(camera->lock);
        return ESP_ERR_INVALID_STATE;
    }

    camera->stop_requested = false;
    camera->frame_count = 0;
    camera->frame_width = 0;
    camera->frame_height = 0;
    camera->pixelformat = 0;
    factory_camera_set_status_locked(camera, FACTORY_CAMERA_STATE_STARTING, "Starting DVP camera...");
    xSemaphoreGive(camera->lock);

    BaseType_t ok = xTaskCreate(factory_camera_task, "factory_camera", FACTORY_CAMERA_TASK_STACK,
                                camera, FACTORY_CAMERA_TASK_PRIORITY, &camera->task);
    if (ok != pdPASS) {
        xSemaphoreTake(camera->lock, portMAX_DELAY);
        factory_camera_set_status_locked(camera, FACTORY_CAMERA_STATE_ERROR, "Preview task create failed");
        camera->task = NULL;
        xSemaphoreGive(camera->lock);
        ESP_LOGE(TAG, "Camera task create failed");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Camera preview requested");
    return ESP_OK;
}

esp_err_t factory_camera_stop_preview(factory_camera_t *camera)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "camera handle is null");

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    if (!camera->task) {
        xSemaphoreGive(camera->lock);
        return ESP_OK;
    }
    camera->stop_requested = true;
    xSemaphoreGive(camera->lock);

    /* Do NOT wait for the task here: this function runs on the LVGL thread
     * (music-player button callback), and the camera task needs the LVGL lock
     * to render frames. Waiting here would dead-lock until the 3 s timeout.
     * The camera task stops by itself shortly; factory_ui_refresh_now() only
     * restarts it after checking camera->state == IDLE. */
    ESP_LOGI(TAG, "Camera stop requested");
    return ESP_OK;
}

esp_err_t factory_camera_set_display(factory_camera_t *camera, lv_display_t *disp)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "camera handle is null");

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    camera->disp = disp;
    xSemaphoreGive(camera->lock);
    return ESP_OK;
}

esp_err_t factory_camera_set_render_enabled(factory_camera_t *camera, bool enable)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "camera handle is null");

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    camera->render_enabled = enable;
    xSemaphoreGive(camera->lock);
    ESP_LOGI(TAG, "Camera rendering %s", enable ? "enabled" : "disabled");
    return ESP_OK;
}

/* 帧缓冲由 camera task 每帧复用：在锁内做一次快照拷贝，
 * 供调用方安全读取，避免「读到一半被下一帧覆盖」。
 * wait_ticks 决定锁被占用时的行为：推理任务等锁，UI 预览则立即放弃。 */
static esp_err_t camera_copy_frame_with_wait(factory_camera_t *camera, uint8_t *dst, size_t dst_size,
                                             uint16_t *width, uint16_t *height,
                                             uint32_t *frame_count, TickType_t wait_ticks)
{
    if (!camera || !dst || !width || !height) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(camera->lock, wait_ticks) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    const size_t bytes = (size_t)camera->frame_width * (size_t)camera->frame_height * 2u;
    if (!camera->source_buf || camera->frame_width == 0u || camera->frame_height == 0u ||
        bytes > dst_size) {
        xSemaphoreGive(camera->lock);
        return ESP_ERR_NOT_FOUND;
    }
    memcpy(dst, camera->source_buf, bytes);
    *width = (uint16_t)camera->frame_width;
    *height = (uint16_t)camera->frame_height;
    if (frame_count != NULL) {
        *frame_count = camera->frame_count;
    }
    xSemaphoreGive(camera->lock);
    return ESP_OK;
}

esp_err_t factory_camera_copy_frame(factory_camera_t *camera, uint8_t *dst, size_t dst_size,
                                    uint16_t *width, uint16_t *height, uint32_t *frame_count)
{
    return camera_copy_frame_with_wait(camera, dst, dst_size, width, height, frame_count,
                                       portMAX_DELAY);
}

esp_err_t factory_camera_try_copy_frame(factory_camera_t *camera, uint8_t *dst, size_t dst_size,
                                        uint16_t *width, uint16_t *height, uint32_t *frame_count)
{
    return camera_copy_frame_with_wait(camera, dst, dst_size, width, height, frame_count, 0);
}

void factory_camera_get_snapshot(factory_camera_t *camera, factory_camera_snapshot_t *snapshot)
{
    if (!camera || !snapshot) {
        return;
    }

    xSemaphoreTake(camera->lock, portMAX_DELAY);
    snapshot->state = camera->state;
    snapshot->frame_width = camera->frame_width;
    snapshot->frame_height = camera->frame_height;
    snapshot->pixelformat = camera->pixelformat;
    snapshot->frame_count = camera->frame_count;
    strlcpy(snapshot->status, camera->status, sizeof(snapshot->status));
    xSemaphoreGive(camera->lock);
}
