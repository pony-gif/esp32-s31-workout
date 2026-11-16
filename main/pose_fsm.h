/*
 * pose_fsm.h —— 统一有限状态机（任务 D，纯 C，模块内部头）
 *
 * READY -> DESCEND_OR_FLEX -> BOTTOM -> ASCEND_OR_EXTEND -> COMPLETE
 * 平板支撑使用 HOLD 单状态 + 持续计时。
 * 仅在 BOTTOM -> ... -> COMPLETE 的完整迁移、且各阶段停留帧数达下限
 * 且经历过 BOTTOM 时计一次有效次数，抑制抖动重复计数。
 */
#ifndef POSE_FSM_H
#define POSE_FSM_H

#include <stdint.h>
#include "app_types.h"
#include "pose_features.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int32_t  mode;
    int32_t  phase;
    uint32_t phase_frames;       /* 当前阶段已停留帧数 */
    uint32_t rep_count;
    float    bottom_min_angle;   /* 本次 BOTTOM 期间最小膝/肘角 */
    float    prev_angle;         /* 上一帧主判据角度，用于判定运动方向 */
    uint8_t  bottom_seen;        /* 本次循环是否到过 BOTTOM */
    uint8_t  counted;            /* 本帧是否完成一次计数 */
    uint8_t  single_side;        /* 俯卧撑仅单侧可用 */
    uint8_t  low_confidence;
    uint32_t hold_ms;
    uint32_t total_frames;
    uint32_t ok_frames;
    uint32_t cur_streak_ms;
    uint32_t best_streak_ms;
    uint32_t last_ts_ms;
    pose_error_t error_mask;
    uint8_t  scores[3];
    uint8_t  score_overall;
    uint8_t  weakest_item;
} pose_fsm_t;

void pose_fsm_init(pose_fsm_t *s, int32_t mode);
void pose_fsm_step(pose_fsm_t *s, const pose_features_t *feat, const pose_frame_t *frame);
void pose_fsm_fill_result(const pose_fsm_t *s, eval_result_t *out);

/* 由 pose_fsm_common.c 提供给三个动作文件 */
uint32_t pose_fsm_min_frames(int32_t phase);
uint8_t  pose_fsm_transition(pose_fsm_t *s, int32_t next);
void     pose_fsm_accumulate(pose_fsm_t *s, pose_error_t e, const pose_features_t *feat);
uint8_t  pose_fsm_falling(float prev, float now);
uint8_t  pose_fsm_rising(float prev, float now);

void pose_fsm_step_squat(pose_fsm_t *s, const pose_features_t *feat);
void pose_fsm_step_pushup(pose_fsm_t *s, const pose_features_t *feat);
void pose_fsm_step_plank(pose_fsm_t *s, const pose_features_t *feat,
                         const pose_frame_t *frame);

#ifdef __cplusplus
}
#endif

#endif /* POSE_FSM_H */
