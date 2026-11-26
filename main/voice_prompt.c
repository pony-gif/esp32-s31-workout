/*
 * voice_prompt.c —— 训练语音提示（离线预录 PCM，零解码）
 *
 * 数据通路：
 *   flash (EMBED_FILES, memory-mapped)
 *      │  16 kHz / 16 bit / 单声道
 *      ▼
 *   线性插值 ×3  +  单声道复制成双声道
 *      │  48 kHz / 16 bit / 立体声
 *      ▼
 *   esp_codec_dev_write()  ← 阻塞等 I2S DMA，任务此时不占 CPU
 *      ▼
 *   ES8389 → PA(GPIO7, BSP 托管) → 喇叭
 *
 * 为什么不用 MP3：训练页 core1 已被推理占满、core0 只剩 7.6%，
 * minimp3 解码要 10~20% 单核；PCM 直出只要 <1%（且大部分在等 DMA）。
 * 素材总量 228 KB，直接嵌 flash 比放 PSRAM 更省（memory-mapped，无需 malloc）。
 */
#include "voice_prompt.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "bsp/audio.h"
#include "esp_codec_dev.h"

#include "app_config.h"

static const char *TAG = "voice";

#if APP_CFG_VOICE_ENABLE

/* ---------------------------------------------------------------- 素材表
 * 文件名在 main/CMakeLists.txt 的 EMBED_FILES 里声明；
 * ESP-IDF 把 pXX_name.pcm 映射成 _binary_pXX_name_pcm_start/_end 两个符号。
 * 顺序必须与 voice_prompt_t 严格一致。 */
extern const uint8_t voice_pcm_p00_start_start[]     asm("_binary_p00_start_pcm_start");
extern const uint8_t voice_pcm_p00_start_end[]       asm("_binary_p00_start_pcm_end");
extern const uint8_t voice_pcm_p01_countdown_start[] asm("_binary_p01_countdown_pcm_start");
extern const uint8_t voice_pcm_p01_countdown_end[]   asm("_binary_p01_countdown_pcm_end");
extern const uint8_t voice_pcm_p02_good_start[]      asm("_binary_p02_good_pcm_start");
extern const uint8_t voice_pcm_p02_good_end[]        asm("_binary_p02_good_pcm_end");
extern const uint8_t voice_pcm_p03_knee_start[]      asm("_binary_p03_knee_pcm_start");
extern const uint8_t voice_pcm_p03_knee_end[]        asm("_binary_p03_knee_pcm_end");
extern const uint8_t voice_pcm_p04_hip_sag_start[]   asm("_binary_p04_hip_sag_pcm_start");
extern const uint8_t voice_pcm_p04_hip_sag_end[]     asm("_binary_p04_hip_sag_pcm_end");
extern const uint8_t voice_pcm_p05_hip_pike_start[]  asm("_binary_p05_hip_pike_pcm_start");
extern const uint8_t voice_pcm_p05_hip_pike_end[]    asm("_binary_p05_hip_pike_pcm_end");
extern const uint8_t voice_pcm_p06_range_start[]     asm("_binary_p06_range_pcm_start");
extern const uint8_t voice_pcm_p06_range_end[]       asm("_binary_p06_range_pcm_end");
extern const uint8_t voice_pcm_p07_trunk_start[]     asm("_binary_p07_trunk_pcm_start");
extern const uint8_t voice_pcm_p07_trunk_end[]       asm("_binary_p07_trunk_pcm_end");
extern const uint8_t voice_pcm_p08_paused_start[]    asm("_binary_p08_paused_pcm_start");
extern const uint8_t voice_pcm_p08_paused_end[]      asm("_binary_p08_paused_pcm_end");
extern const uint8_t voice_pcm_p09_asymmetry_start[] asm("_binary_p09_asymmetry_pcm_start");
extern const uint8_t voice_pcm_p09_asymmetry_end[]   asm("_binary_p09_asymmetry_pcm_end");

typedef struct {
    const uint8_t *begin;
    const uint8_t *end;
} voice_clip_t;

static const voice_clip_t s_clip[VOICE_PROMPT_NUM] = {
    [VOICE_PROMPT_START]     = { voice_pcm_p00_start_start,     voice_pcm_p00_start_end },
    [VOICE_PROMPT_COUNTDOWN] = { voice_pcm_p01_countdown_start, voice_pcm_p01_countdown_end },
    [VOICE_PROMPT_GOOD]      = { voice_pcm_p02_good_start,      voice_pcm_p02_good_end },
    [VOICE_PROMPT_KNEE]      = { voice_pcm_p03_knee_start,      voice_pcm_p03_knee_end },
    [VOICE_PROMPT_HIP_SAG]   = { voice_pcm_p04_hip_sag_start,   voice_pcm_p04_hip_sag_end },
    [VOICE_PROMPT_HIP_PIKE]  = { voice_pcm_p05_hip_pike_start,  voice_pcm_p05_hip_pike_end },
    [VOICE_PROMPT_RANGE]     = { voice_pcm_p06_range_start,     voice_pcm_p06_range_end },
    [VOICE_PROMPT_TRUNK]     = { voice_pcm_p07_trunk_start,     voice_pcm_p07_trunk_end },
    [VOICE_PROMPT_PAUSED]    = { voice_pcm_p08_paused_start,    voice_pcm_p08_paused_end },
    [VOICE_PROMPT_ASYMMETRY] = { voice_pcm_p09_asymmetry_start, voice_pcm_p09_asymmetry_end },
};

static const char *const s_name[VOICE_PROMPT_NUM] = {
    "start", "countdown", "good", "knee", "hip_sag",
    "hip_pike", "range", "trunk", "paused", "asymmetry",
};

/* ---------------------------------------------------------------- 状态 */

typedef struct {
    uint8_t  id;
    uint8_t  prio;
    uint32_t at_ms;
} voice_req_t;

static QueueHandle_t          s_queue;
static TaskHandle_t           s_task;
static esp_codec_dev_handle_t s_spk;      /* 常驻打开，避免每次播放的开关咔哒声 */
static volatile bool          s_busy;
static volatile bool          s_stop_req;

static uint32_t s_played;
static uint32_t s_dropped;
static uint32_t s_last_ms[VOICE_PROMPT_NUM];      /* 每条短语上次投递时刻 */
static uint32_t s_err_ms[APP_CFG_VOICE_ERR_MAX_IN_WINDOW];  /* 低优先级播报的环形时间戳 */

static inline uint32_t voice_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* 打开一次 codec 并常驻。BSP 的 speaker_init 内部会 bsp_audio_init() 并托管 PA，
 * 所以这里不需要自己处理 I2S / PA 引脚。 */
static esp_err_t voice_hw_open(void)
{
    if (s_spk != NULL) {
        return ESP_OK;
    }
    s_spk = bsp_audio_codec_speaker_init();
    if (s_spk == NULL) {
        ESP_LOGE(TAG, "speaker init failed (no audio output)");
        return ESP_FAIL;
    }
    esp_codec_dev_sample_info_t info = { 0 };
    info.bits_per_sample = 16;
    info.channel         = 2;
    info.channel_mask    = 0x03;
    info.sample_rate     = 48000;
    if (esp_codec_dev_open(s_spk, &info) != 0) {
        ESP_LOGE(TAG, "codec open failed");
        s_spk = NULL;
        return ESP_FAIL;
    }
    esp_codec_dev_set_out_vol(s_spk, APP_CFG_VOICE_VOLUME);
    ESP_LOGI(TAG, "audio ready (48 kHz / 16 bit / stereo, vol=%d)", APP_CFG_VOICE_VOLUME);
    return ESP_OK;
}

/* 播一条短语：16k 单声道 → 48k 立体声（线性插值 ×3）。
 * 分块写，块大小取 256 个输入样本（= 1536 个 int16 输出 = 3 KB），
 * 既让 I2S DMA 有连续供数，又不至于把栈撑爆。 */
#define VOICE_IN_CHUNK (256)

static void voice_play_clip(voice_prompt_t id)
{
    const voice_clip_t *c = &s_clip[id];
    const int16_t *pcm = (const int16_t *)c->begin;
    const size_t total = (size_t)(c->end - c->begin) / sizeof(int16_t);

    int16_t out[VOICE_IN_CHUNK * 3 * 2];

    s_busy = true;
    for (size_t i = 0; i < total; i += VOICE_IN_CHUNK) {
        if (s_stop_req) {
            break;
        }
        const size_t cnt = (total - i < VOICE_IN_CHUNK) ? (total - i) : VOICE_IN_CHUNK;

        for (size_t k = 0; k < cnt; k++) {
            const int16_t s0 = pcm[i + k];
            const int16_t s1 = (i + k + 1 < total) ? pcm[i + k + 1] : s0;
            const int32_t d  = (int32_t)s1 - (int32_t)s0;

            /* 每个输入样本产生 3 个输出样本：原值、1/3 处、2/3 处。 */
            const int16_t m1 = (int16_t)((int32_t)s0 + d / 3);
            const int16_t m2 = (int16_t)((int32_t)s0 + (d * 2) / 3);

            int16_t *o = &out[k * 6];
            o[0] = s0; o[1] = s0;   /* L, R */
            o[2] = m1; o[3] = m1;
            o[4] = m2; o[5] = m2;
        }

        const int bytes = (int)(cnt * 6 * sizeof(int16_t));
        if (esp_codec_dev_write(s_spk, out, bytes) != 0) {
            ESP_LOGW(TAG, "write failed, dropping the rest of clip %u", (unsigned)id);
            break;
        }
    }
    s_busy = false;
}

static void voice_task(void *arg)
{
    (void)arg;
    voice_req_t req;

    for (;;) {
        if (xQueueReceive(s_queue, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (req.id >= VOICE_PROMPT_NUM) {
            continue;
        }
        if (s_stop_req) {
            s_stop_req = false;
            s_busy = false;
            continue;
        }
        if (voice_hw_open() != ESP_OK) {
            continue;
        }

        s_played++;
        voice_play_clip((voice_prompt_t)req.id);
        ESP_LOGD(TAG, "played %s (prio=%u)", s_name[req.id], (unsigned)req.prio);
    }
}

#endif /* APP_CFG_VOICE_ENABLE */

/* ---------------------------------------------------------------- 公共接口 */

esp_err_t voice_prompt_init(void)
{
#if APP_CFG_VOICE_ENABLE
    if (s_queue != NULL) {
        return ESP_OK;
    }
    s_queue = xQueueCreate(APP_CFG_VOICE_QUEUE_LEN, sizeof(voice_req_t));
    if (s_queue == NULL) {
        ESP_LOGE(TAG, "queue create failed");
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(voice_task, "voice", APP_CFG_VOICE_TASK_STACK_BYTES,
                                NULL, APP_CFG_VOICE_TASK_PRIO, &s_task,
                                APP_CFG_VOICE_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "voice prompts ready: %d clips, task core %d prio %d",
             (int)VOICE_PROMPT_NUM, APP_CFG_VOICE_TASK_CORE, APP_CFG_VOICE_TASK_PRIO);
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

void voice_prompt_play(voice_prompt_t id, uint8_t prio)
{
#if APP_CFG_VOICE_ENABLE
    if (s_queue == NULL || id >= VOICE_PROMPT_NUM) {
        return;
    }

    const uint32_t now = voice_now_ms();

    /* 同一条短语去抖：推理 3~4 fps，同一个错误会连续出现。 */
    if (s_last_ms[id] != 0u && (now - s_last_ms[id]) < APP_CFG_VOICE_MIN_REPEAT_MS) {
        s_dropped++;
        return;
    }

    /* 低优先级（动作纠错）受开题报告要求的 10 s / ≤2 次 约束。 */
    if (prio <= (uint8_t)VOICE_PRIO_LOW) {
        uint32_t in_win = 0;
        uint32_t slot = 0;
        for (int i = 0; i < (int)APP_CFG_VOICE_ERR_MAX_IN_WINDOW; i++) {
            if (s_err_ms[i] != 0u && (now - s_err_ms[i]) < APP_CFG_VOICE_ERR_WINDOW_MS) {
                in_win++;
            } else {
                slot = (uint32_t)i;      /* 复用第一个已过期的槽 */
            }
        }
        if (in_win >= APP_CFG_VOICE_ERR_MAX_IN_WINDOW) {
            s_dropped++;
            return;
        }
        s_err_ms[slot] = now;
    }

    s_last_ms[id] = now;

    const voice_req_t req = { .id = (uint8_t)id, .prio = prio, .at_ms = now };
    if (xQueueSend(s_queue, &req, 0) != pdTRUE) {
        /* 队列满：丢最旧的一条，保证新提示不被积压挡住。 */
        voice_req_t old;
        (void)xQueueReceive(s_queue, &old, 0);
        (void)xQueueSend(s_queue, &req, 0);
        s_dropped++;
    }
#else
    (void)id;
    (void)prio;
#endif
}

void voice_prompt_stop(void)
{
#if APP_CFG_VOICE_ENABLE
    if (s_queue == NULL) {
        return;
    }
    xQueueReset(s_queue);
    s_stop_req = true;
#endif
}

uint32_t voice_prompt_played(void)
{
#if APP_CFG_VOICE_ENABLE
    return s_played;
#else
    return 0u;
#endif
}

uint32_t voice_prompt_dropped(void)
{
#if APP_CFG_VOICE_ENABLE
    return s_dropped;
#else
    return 0u;
#endif
}

bool voice_prompt_is_busy(void)
{
#if APP_CFG_VOICE_ENABLE
    return s_busy;
#else
    return false;
#endif
}