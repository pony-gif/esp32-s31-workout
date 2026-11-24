/*
 * pose_filter.h —— 关键点预处理流水线（任务 B，纯 C）
 *
 * 流水线顺序（每级可用 app_config.h 里的 APP_CFG_EVAL_*_ENABLED 单独关闭，
 * 供论文做消融实验）：
 *   1. 置信度剔除 + 相邻帧线性插值（最多补 APP_CFG_INTERP_MAX_FRAMES 帧）
 *      —— 两帧间隔超过 APP_CFG_EVAL_FRAME_GAP_MAX_MS 时清空插值/平滑历史（掉帧保护）
 *   2. 左右肢段长度比约束（APP_CFG_LIMB_RATIO_MIN/MAX）
 *   3. 限幅滤波（单帧位移 > APP_CFG_JUMP_TORSO_RATIO * 躯干长）
 *   4. APP_CFG_SMOOTH_WINDOW_FRAMES 帧滑动平均
 *   5. READY 站立帧一次性像素尺度标定（nose→ankle 距离 / 用户输入的身高 cm）
 *
 * 纯 C，仅标准 C + 契约头；不 include 任何 ESP-IDF / FreeRTOS / LVGL 头。
 * 不使用堆内存，结构体由调用方静态分配。
 */
#ifndef POSE_FILTER_H
#define POSE_FILTER_H

#include <stdint.h>
#include "app_types.h"
#include "app_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float    last[APP_KP_COUNT][2];
    float    prev[APP_KP_COUNT][2];
    uint8_t  last_ok[APP_KP_COUNT];
    uint8_t  prev_ok[APP_KP_COUNT];
    uint32_t miss[APP_KP_COUNT];          /* 连续缺失帧数 */

    /* 限幅专用历史：保存「限幅后、平滑前」的坐标。
     * 若用平滑后的 last 做跳变比较，限幅与滑动平均会互相牵制，
     * 使大幅但连续的动作永远收敛不到真实角度。 */
    float    jump_last[APP_KP_COUNT][2];
    uint8_t  jump_last_ok[APP_KP_COUNT];

    float    hist[APP_CFG_SMOOTH_WINDOW_FRAMES][APP_KP_COUNT][2];
    uint32_t hist_len;
    uint32_t hist_pos;

    /* 自适应 EMA 状态：ema 是平滑后的坐标，ema_dev 是该点「近期典型偏差」
     * （|新值 - ema| 的滑动平均），用于 Hampel 离群判定与速度自适应。
     * ema_reject：连续被判离群的帧数，超过上限后强制接受，避免"钉死"。 */
    float    ema[APP_KP_COUNT][2];
    float    ema_dev[APP_KP_COUNT];
    uint8_t  ema_ok[APP_KP_COUNT];
    uint8_t  ema_dev_ok[APP_KP_COUNT];
    uint8_t  ema_reject[APP_KP_COUNT];

    float    scale_px_per_cm;
    uint8_t  scale_fixed;                /* 标定成功后固定，不再随帧变化 */
    uint8_t  scale_warn;                 /* 标定失败 / 用户未输入身高：由上层打印告警 */
    uint8_t  height_user_set;
    float    height_cm;
    float    score_min;
    uint32_t last_ts_ms;                 /* 上一帧时间戳：用于掉帧保护 */
} pose_filter_t;

/* 初始化。height_cm<=0 或 user_set=0 时回退到默认身高并置 scale_warn。 */
void pose_filter_init(pose_filter_t *s, float height_cm, uint8_t user_set, float score_min);

/*
 * 处理一帧。in 只读，out 由调用方提供（可与 in 同一地址吗？不可以，需两块缓冲）。
 * phase_hint 为 pose_phase_t，仅 POSE_PHASE_READY 会触发一次性尺度标定。
 * 返回 1 表示 out 可用，0 表示参数非法或核心点全部缺失。
 */
uint8_t pose_filter_run(pose_filter_t *s, const pose_frame_t *in,
                        pose_frame_t *out, int32_t phase_hint);

float   pose_filter_scale(const pose_filter_t *s);
uint8_t pose_filter_scale_fixed(const pose_filter_t *s);
uint8_t pose_filter_scale_warn(const pose_filter_t *s);

#ifdef __cplusplus
}
#endif

#endif /* POSE_FILTER_H */
