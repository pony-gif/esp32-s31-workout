/*
 * device_usage.c —— 精简版真实设备占用日志
 *
 * 设计原则（「不打印大批量资源日志，只保留精细的」）：
 *   - 启动只输出 3 行精确数值汇总：Flash 关键分区 / 内存 / 模型状态。
 *     不再逐条枚举分区表、任务栈、SD 卡，也不打印 esp-dl profile 大表或横幅。
 *   - 周期检测仍按 APP_CFG_USAGE_LOG_PERIOD_MS 运行，但只在内存显著下降
 *     或刷新历史最低水位时打印一行；稳定运行时串口完全静默。
 *   - 所有数值仍来自运行时查询（esp_partition / heap_caps / esp_timer），
 *     不使用预估值；模型分区通过 esp_partition_read 实读 EDL2 头校验。
 */
#include "device_usage.h"

#include "app_config.h"
#include "bsp/esp32_s31_korvo.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "pose_model.h"

static const char *TAG = "device_usage";
static esp_timer_handle_t s_timer;

/* 周期检测的基线：只在数值相对基线发生有意义变化时输出。 */
static size_t s_last_int_free;
static size_t s_last_psram_free;
static size_t s_last_int_min;
static size_t s_last_psram_min;

void device_usage_print_boot(void)
{
    /* ---- 1) Flash：只报 app 与 model 两个关键分区，model 实读 EDL2 头 ---- */
    const esp_partition_t *app = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
    const esp_partition_t *model = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS,
        POSE_MODEL_PARTITION_LABEL);

    uint8_t hdr[16] = {0};
    esp_err_t hdr_err = ESP_ERR_NOT_FOUND;
    if (model != NULL) {
        hdr_err = esp_partition_read(model, 0u, hdr, sizeof(hdr));
    }
    const int magic_ok = (hdr[0] == 'E' && hdr[1] == 'D' && hdr[2] == 'L' && hdr[3] == '2');

    ESP_LOGI(TAG, "[usage] flash: app=%u KB | model=%u KB used=%u KB (%.1f%%) hdr=%s read=%s",
             (unsigned)(app != NULL ? app->size / 1024u : 0u),
             (unsigned)(model != NULL ? model->size / 1024u : 0u),
             (unsigned)(APP_CFG_MODEL_FILE_BYTES / 1024u),
             (double)(model != NULL
                          ? (float)APP_CFG_MODEL_FILE_BYTES * 100.0f / (float)model->size
                          : 0.0f),
             (magic_ok ? "EDL2" : "invalid"),
             (hdr_err == ESP_OK ? "ok" : esp_err_to_name(hdr_err)));

    /* ---- 2) 内存：当前空闲 / 历史最低 / 最大连续块，一行给全 ---- */
    const size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t int_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    const size_t int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    const size_t int_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    const size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    const size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    const size_t psram_min = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    const size_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);

    ESP_LOGI(TAG, "[usage] mem: internal %u/%u KB min=%u KB blk=%u KB | "
                  "psram %u/%u KB min=%u KB blk=%u KB",
             (unsigned)(int_free / 1024u), (unsigned)(int_total / 1024u),
             (unsigned)(int_min / 1024u), (unsigned)(int_largest / 1024u),
             (unsigned)(psram_free / 1024u), (unsigned)(psram_total / 1024u),
             (unsigned)(psram_min / 1024u), (unsigned)(psram_largest / 1024u));

    /* ---- 3) 模型状态：一行，失败时带具体原因 ---- */
    ESP_LOGI(TAG, "[usage] model: ready=%u src=%s err=%s",
             (unsigned)pose_model_is_ready(), pose_model_location(), pose_model_last_error());

    /* 记录基线，供周期检测比较；之后稳定时不再打印。 */
    s_last_int_free = int_free;
    s_last_psram_free = psram_free;
    s_last_int_min = int_min;
    s_last_psram_min = psram_min;
}

void device_usage_print_periodic(void)
{
    const size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    const size_t int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    const size_t psram_min = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    const size_t delta = (size_t)APP_CFG_USAGE_LOG_DELTA_KB * 1024u;

    /* 只报有意义的变化：刷新历史最低，或空闲内存相对基线明显下降。
     * 长时间稳定运行时这里一行都不输出。 */
    const int first = (s_last_int_free == 0u && s_last_psram_free == 0u);
    const int new_low = (int_min < s_last_int_min) || (psram_min < s_last_psram_min);
    const int dropped =
        ((s_last_int_free > int_free) && (s_last_int_free - int_free >= delta)) ||
        ((s_last_psram_free > psram_free) && (s_last_psram_free - psram_free >= delta));
    if (!first && !new_low && !dropped) {
        return;
    }

    ESP_LOGI(TAG, "[usage] mem change: internal %u KB (min %u KB) | psram %u KB (min %u KB) | t=%u ms",
             (unsigned)(int_free / 1024u), (unsigned)(int_min / 1024u),
             (unsigned)(psram_free / 1024u), (unsigned)(psram_min / 1024u),
             (unsigned)(esp_timer_get_time() / 1000));

    s_last_int_free = int_free;
    s_last_psram_free = psram_free;
    s_last_int_min = int_min;
    s_last_psram_min = psram_min;
}

static void usage_timer_cb(void *arg)
{
    (void)arg;
    device_usage_print_periodic();
#if CONFIG_IDF_TARGET_ESP32S31
    /* bounce 相位诊断（见 esp_lcd override）：期望 eof=fb_size/bb_size（2 行 bounce 时为
     * 240）、pos 每帧回到 0 或 <= 1 个 bounce 缓冲、anchors 随 frames 同步增长。 */
    esp_lcd_panel_handle_t panel = bsp_display_get_panel();
    if (panel != NULL) {
        uint32_t d[9] = {0};
        esp_lcd_rgb_panel_dbg_get(d);
        ESP_LOGI(TAG, "[lcd.dbg] frames=%u eof(min/last/max)=%u/%u/%u pos=%u bb_fb=%u cur_fb=%u anchor=%u short=%u",
                 (unsigned)d[0], (unsigned)d[1], (unsigned)d[2], (unsigned)d[3],
                 (unsigned)d[4], (unsigned)d[5], (unsigned)d[6], (unsigned)d[7],
                 (unsigned)d[8]);
        if (d[8] != 0u) {
            ESP_LOGW(TAG, "[lcd.dbg] WARN %u frame(s) had incomplete bounce stream in last window "
                          "(LCD underrun: PSRAM too busy -> picture rolls/shifts)",
                     (unsigned)d[8]);
        }
    }
#endif
}

void device_usage_start_periodic(void)
{
    if (s_timer != NULL) {
        return;
    }
    const esp_timer_create_args_t args = {
        .callback = usage_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "usage_log",
        .skip_unhandled_events = true,
    };
    if (esp_timer_create(&args, &s_timer) != ESP_OK) {
        ESP_LOGW(TAG, "periodic usage check create failed");
        return;
    }
    esp_timer_start_periodic(s_timer, (uint64_t)APP_CFG_USAGE_LOG_PERIOD_MS * 1000u);
    /* 只做检测、默认静默，不再宣告定时器启动。 */
}
