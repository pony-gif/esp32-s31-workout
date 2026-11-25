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

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

/* ---- CPU 占用（按核）-----------------------------------------------
 * FreeRTOS SMP 给每个核各建一个空闲任务（固定绑核，名字都是 "IDLE"），
 * 因此「本窗口内该核 IDLE 任务的运行时长 / 窗口时长」就是该核的空闲率，
 * 使用率 = 100% - 空闲率。
 *
 * 为什么不用「按 xCoreID 汇总各任务时间」：工程里有多个无亲和性任务
 * （factory_audio / factory_camera / factory_net / factory_uvc …），它们在
 * 两个核之间会迁移，uxTaskGetSystemState 只给出全局累计时间，无法拆核；
 * 而 IDLE 任务天然绑核，是唯一可靠的「每核」基准。
 *
 * 依赖 sdkconfig：
 *   CONFIG_FREERTOS_USE_TRACE_FACILITY=y               （uxTaskGetSystemState）
 *   CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y          （ulRunTimeCounter）
 *   CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER=y   （计数单位 = us）
 * 采样窗口 = APP_CFG_USAGE_LOG_PERIOD_MS（10 s）：窗口再短会因为迁移抖动。
 * 诊断成本：每次任务切换多一次 esp_timer 读取（kHZ=1000 下约 1~2% CPU）。
 * ---------------------------------------------------------------- */
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY
#define CPU_STAT_MAX_TASKS  (32)
#define CPU_STAT_TOP_N      (4)

typedef struct {
    const char *name;
    uint32_t    us;
} cpu_top_t;

static TaskHandle_t s_cpu_prev_handle[CPU_STAT_MAX_TASKS];
static uint32_t     s_cpu_prev_runtime[CPU_STAT_MAX_TASKS];
static UBaseType_t  s_cpu_prev_count;
static uint32_t     s_cpu_prev_us;
static int          s_cpu_primed;

/* 保存当前快照，供下一个窗口做差。 */
static void cpu_stat_snapshot(const TaskStatus_t *st, UBaseType_t count, uint32_t now)
{
    s_cpu_prev_count = count;
    for (UBaseType_t i = 0; i < count; i++) {
        s_cpu_prev_handle[i] = st[i].xHandle;
        s_cpu_prev_runtime[i] = (uint32_t)st[i].ulRunTimeCounter;
    }
    s_cpu_prev_us = now;
}

static void cpu_usage_log(void)
{
    static TaskStatus_t s_status[CPU_STAT_MAX_TASKS];
    const uint32_t now = (uint32_t)esp_timer_get_time();
    const UBaseType_t count = uxTaskGetSystemState(s_status, CPU_STAT_MAX_TASKS, NULL);

    if (!s_cpu_primed || now <= s_cpu_prev_us) {
        cpu_stat_snapshot(s_status, count, now);
        s_cpu_primed = 1;
        return;
    }

    const uint32_t window = now - s_cpu_prev_us;
    uint32_t idle_us[2] = {0u, 0u};
    /* 每个核各有一个空闲任务且固定绑核。TaskStatus_t 在 IDF 里没有 xCoreID
     * 字段（未开 configTASKLIST_INCLUDE_COREID），而两个 IDLE 任务同名，
     * 所以只能拿句柄来区分它们各自属于哪个核。 */
    const TaskHandle_t idle_h[2] = {
        xTaskGetIdleTaskHandleForCore(0),
        xTaskGetIdleTaskHandleForCore(1),
    };
    if (idle_h[0] == NULL || idle_h[1] == NULL) {
        ESP_LOGW(TAG, "[cpu] idle task handle not found (core0=%p core1=%p)",
                 (void *)idle_h[0], (void *)idle_h[1]);
        cpu_stat_snapshot(s_status, count, now);
        return;
    }
    cpu_top_t top[CPU_STAT_TOP_N] = {{0}};

    for (UBaseType_t i = 0; i < count; i++) {
        uint32_t prev_rt = 0u;
        int found = 0;
        for (UBaseType_t j = 0; j < s_cpu_prev_count; j++) {
            if (s_cpu_prev_handle[j] == s_status[i].xHandle) {
                prev_rt = s_cpu_prev_runtime[j];
                found = 1;
                break;
            }
        }
        if (!found) {
            continue;   /* 窗口内新建的任务，这一轮不参与统计 */
        }
        const uint32_t delta = (uint32_t)s_status[i].ulRunTimeCounter - prev_rt;
        const char *name = (s_status[i].pcTaskName != NULL) ? s_status[i].pcTaskName : "?";

        if (s_status[i].xHandle == idle_h[0]) {
            idle_us[0] += delta;            /* core0 空闲时长 */
            continue;                       /* 空闲任务不参与 top 排名 */
        }
        if (s_status[i].xHandle == idle_h[1]) {
            idle_us[1] += delta;            /* core1 空闲时长 */
            continue;
        }

        for (int k = 0; k < CPU_STAT_TOP_N; k++) {
            if (delta > top[k].us) {
                for (int m = CPU_STAT_TOP_N - 1; m > k; m--) {
                    top[m] = top[m - 1];
                }
                top[k].name = name;
                top[k].us = delta;
                break;
            }
        }
    }

    cpu_stat_snapshot(s_status, count, now);
    if (window == 0u) {
        return;
    }

    const float core0 = 100.0f - (100.0f * (float)idle_us[0] / (float)window);
    const float core1 = 100.0f - (100.0f * (float)idle_us[1] / (float)window);

    char tops[176];
    size_t off = 0;
    for (int k = 0; k < CPU_STAT_TOP_N && top[k].name != NULL; k++) {
        const int w = snprintf(tops + off, sizeof(tops) - off, "%s%s=%.1f%%",
                               (k == 0 ? "" : " "), top[k].name,
                               (double)(100.0f * (float)top[k].us / (float)window));
        if (w <= 0 || (size_t)w >= sizeof(tops) - off) {
            off = sizeof(tops) - 1u;
            break;
        }
        off += (size_t)w;
    }
    tops[off] = '\0';

    ESP_LOGI(TAG, "[cpu] core0=%.1f%% core1=%.1f%% (win=%u ms) | top: %s",
             (double)core0, (double)core1, (unsigned)(window / 1000u), tops);
}
#endif /* CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY */

static void usage_timer_cb(void *arg)
{
    (void)arg;
    device_usage_print_periodic();
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY
    /* 每核占用：以两个 IDLE 任务的运行时长反推（见 cpu_usage_log 注释）。 */
    cpu_usage_log();
#endif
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

    /* GT911 INT 门控读统计（见 esp_lcd_touch_gt911.c 的 [PROJECT MOD]）。
     * INT 是 ACTIVE LOW：空闲靠硬件上拉为 1，有报告时被控制器拉低为 0。
     * 判读方法：
     *   - skipped 持续增长 + INT=1（空闲）-> 门控生效，空闲时完全不碰 I2C（期望状态）
     *   - issued 只在触摸时明显增长 -> 正常
     *   - issued 一直猛涨 / INT 长期为 0 -> 有东西把它拉着，或 INT 线/极性与预期不符
     *   - forced 增长快 -> 500 ms 看门狗在兜底（说明 INT 一直没回到 1，极性要复核） */
    bsp_touch_int_stats_t ts;
    if (bsp_touch_int_stats(&ts) == ESP_OK) {
        ESP_LOGI(TAG, "[touch] INT-gated reads: skipped=%u issued=%u (forced=%u) INT=%d",
                 (unsigned)ts.skipped, (unsigned)ts.reads, (unsigned)ts.forced, ts.int_level);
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
