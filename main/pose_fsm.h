/*
 * pose_fsm.h —— 统一有限状态机（任务 D，纯 C，模块内部头）
 *
 * READY -> DESCEND_OR_FLEX -> BOTTOM -> ASCEND_OR_EXTEND -> COMPLETE
 * 平板支撑使用 HOLD 单状态 + 持续计时。
 * 仅在 BOTTOM -> ... -> COMPLETE 的完整迁移、且各阶段停留「时长（ms）」达下限
 * 且经历过 BOTTOM 时计一次有效次数，抑制抖动重复计数。
 * 注意：本机推理 3~4 fps 且波动，所有门限均为毫秒（app_config.h 的 *_MIN_MS），
 * 帧数宏仅作 3.5 fps 下的等效值参考。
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
    /* ---- 时间语义（3~4 fps 波动下用毫秒代替帧数判定）---- */
    uint32_t phase_ms;           /* 当前阶段已停留时长（ms），迁移确认的主判据 */
    uint32_t dt_ms;              /* 本帧与上一帧的时间差（已夹紧到合理区间） */
    uint32_t err_since_ms[9];    /* 各错误首次出现的时刻，0 表示当前未出现 */
    uint8_t  err_frames[9];      /* 各错误连续出现帧数（帧数兜底确认） */
    uint32_t rep_start_ms;       /* 本次 rep 起点（离开 READY 的时刻） */
    uint32_t rep_ms;             /* 最近一次完成的 rep 用时（ms） */
    uint32_t bottom_ms;          /* 本次 BOTTOM 累计停留（ms） */
    uint8_t  stale;              /* 本帧是否为掉帧（间隔超过上限） */
    uint32_t now_ms;             /* 当前帧时间戳（accumulate 用它算持续时间） */
    pose_error_t error_mask;     /* 历史累计（结果页统计用） */
    pose_error_t warn_mask;      /* 当前已确认、需要提示的错误（UI 用） */
    /* ---- 按 rep 结算的评分：只有完整走完「下放→底部→上起」才结算一次 ---- */
    pose_error_t rep_error_mask; /* 本次 rep 内（DESCEND/BOTTOM/ASCEND）出现的错误 */
    uint32_t rep_scored_frames;  /* 本次 rep 内参与评估的帧数 */
    uint32_t scored_reps;        /* 已结算 rep 数 */
    uint32_t sum_overall;        /* 已结算 rep 的分数累计（求平均用） */
    uint32_t sum_range;
    uint32_t sum_alignment;
    uint32_t sum_stability;
    uint8_t  last_overall;       /* 最近一次 rep 的分项分 */
    uint8_t  last_range;
    uint8_t  last_alignment;
    uint8_t  last_stability;
    /* ---- 关键关节角度（每帧从 pose_features 拷贝，供训练页显示）---- */
    float    ang_main_deg;
    float    ang_left_deg;
    float    ang_right_deg;
    float    ang_aux_deg;
    uint8_t  scores[3];
    uint8_t  score_overall;
    uint8_t  weakest_item;
} pose_fsm_t;

void pose_fsm_init(pose_fsm_t *s, int32_t mode);
void pose_fsm_step(pose_fsm_t *s, const pose_features_t *feat, const pose_frame_t *frame);
void pose_fsm_fill_result(const pose_fsm_t *s, eval_result_t *out);

/* 由 pose_fsm_common.c 提供给三个动作文件 */
uint32_t pose_fsm_min_ms(int32_t phase);
uint8_t  pose_fsm_transition(pose_fsm_t *s, int32_t next);
void     pose_fsm_accumulate(pose_fsm_t *s, pose_error_t e, const pose_features_t *feat);
/* 方向判定：按 deg/s 归一化，dt_ms 由 pose_fsm_step 计算（已夹紧）。 */
uint8_t  pose_fsm_falling(float prev, float now, uint32_t dt_ms);
uint8_t  pose_fsm_rising(float prev, float now, uint32_t dt_ms);

void pose_fsm_step_squat(pose_fsm_t *s, const pose_features_t *feat);
void pose_fsm_step_pushup(pose_fsm_t *s, const pose_features_t *feat);
void pose_fsm_step_plank(pose_fsm_t *s, const pose_features_t *feat,
                         const pose_frame_t *frame);

#ifdef __cplusplus
}
#endif

#endif /* POSE_FSM_H */
