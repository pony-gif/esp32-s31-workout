/*
 * voice_prompt.h —— 训练语音提示（离线预录，零解码）
 *
 * 设计要点（见 docs §15.34）：
 *  - 素材是 16 kHz / 16 bit / 单声道 PCM，用 Windows 中文 TTS 离线生成，
 *    以 EMBED_FILES 直接嵌进固件（flash memory-mapped，运行时零解码、零 malloc）。
 *  - 任务绑 **core0**（训练页 core1 被推理占满 99.7%），优先级 2，低于 LVGL(5)
 *    与 video_grab(3)；空闲时永久阻塞在队列上 —— 稳态 0% CPU。
 *  - 播放时把 16 kHz 单声道实时插值到 48 kHz 立体声喂给 ES8389，
 *    之后阻塞在 esp_codec_dev_write()（等 I2S DMA），几乎不占 CPU。
 *  - 带宽需求 0.183 MB/s，相对 LCD bounce 34.6 MB/s 可忽略。
 */
#ifndef VOICE_PROMPT_H
#define VOICE_PROMPT_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 与 main/voice_pcm 目录下的 pXX_*.pcm 及 voice_prompt.c 的 s_clip[] 顺序严格一一对应。 */
typedef enum {
    VOICE_PROMPT_START = 0,   /* 开始训练 */
    VOICE_PROMPT_COUNTDOWN,   /* 三，二，一 */
    VOICE_PROMPT_GOOD,        /* 很好 */
    VOICE_PROMPT_KNEE,        /* 注意膝盖 */
    VOICE_PROMPT_HIP_SAG,     /* 塌腰了 */
    VOICE_PROMPT_HIP_PIKE,    /* 撅臀了 */
    VOICE_PROMPT_RANGE,       /* 幅度不够 */
    VOICE_PROMPT_TRUNK,       /* 躯干前倾 */
    VOICE_PROMPT_PAUSED,      /* 已暂停 */
    VOICE_PROMPT_ASYMMETRY,   /* 左右不对称 */
    VOICE_PROMPT_NUM
} voice_prompt_t;

/* 播报优先级：数值大的可以打断数值小的；同级不打断。 */
typedef enum {
    VOICE_PRIO_LOW  = 1,      /* 动作纠错（会频繁触发，需节流） */
    VOICE_PRIO_MID  = 2,      /* 状态变化：开始 / 倒计时 / 暂停 */
    VOICE_PRIO_HIGH = 3,      /* 预留：本组完成等关键节点 */
} voice_prio_t;

/* 创建任务与队列（幂等）。返回 ESP_OK 表示可用；失败只影响播报，不影响训练。 */
esp_err_t voice_prompt_init(void);

/* 投递一条播报请求。非阻塞，可在任意任务里调用（包括 LVGL 线程）。
 * 队列满时按"低优先级先丢"的策略处理，绝不等待。 */
void voice_prompt_play(voice_prompt_t id, uint8_t prio);

/* 立刻停止当前播报并清空队列（切页/退出时用）。 */
void voice_prompt_stop(void);

/* 统计：已播报条数 / 因节流或队列满而丢弃的条数。 */
uint32_t voice_prompt_played(void);
uint32_t voice_prompt_dropped(void);

/* 是否正在播报（调试/日志用）。 */
bool voice_prompt_is_busy(void);

#ifdef __cplusplus
}
#endif

#endif /* VOICE_PROMPT_H */