/*
 * pose_fsm_common.c —— FSM 通用骨架（任务 D，纯 C）
 * 多帧确认、计数抑制、评分汇总、结果填充、动作分派。
 */
#include "pose_fsm.h"

#include <string.h>
#include "app_config.h"
#include "pose_rules.h"

/* 结算一次完整 rep 的分数：只统计「本次 rep 内（DESCEND/BOTTOM/ASCEND）」的错误。
 * 训练刚开始的空帧、抬手臂等无关动作都不会进入评分 —— 用户提出的"一启动训练就扣分"
 * 就是原实现把每帧错误直接累进历史 mask 造成的。
 * 训练页分数 = 已结算 rep 的平均分；last_* 是最近一次 rep 的分（更直观）。 */
static void pf_settle_rep(pose_fsm_t *s)
{
    uint8_t sc[3] = { 100u, 100u, 100u };
    uint8_t overall = 100u;
    const uint8_t weakest = pose_rules_score(s->rep_error_mask, sc, &overall);
    s->last_overall = overall;
    s->last_range = sc[SCORE_ITEM_RANGE];
    s->last_alignment = sc[SCORE_ITEM_ALIGNMENT];
    s->last_stability = sc[SCORE_ITEM_STABILITY];
    s->sum_overall += overall;
    s->sum_range += sc[SCORE_ITEM_RANGE];
    s->sum_alignment += sc[SCORE_ITEM_ALIGNMENT];
    s->sum_stability += sc[SCORE_ITEM_STABILITY];
    s->scored_reps++;
    s->score_overall = (uint8_t)(s->sum_overall / s->scored_reps);
    s->scores[SCORE_ITEM_RANGE] = (uint8_t)(s->sum_range / s->scored_reps);
    s->scores[SCORE_ITEM_ALIGNMENT] = (uint8_t)(s->sum_alignment / s->scored_reps);
    s->scores[SCORE_ITEM_STABILITY] = (uint8_t)(s->sum_stability / s->scored_reps);
    s->weakest_item = weakest;
    s->rep_error_mask = 0u;
    s->rep_scored_frames = 0u;
}

uint32_t pose_fsm_min_ms(int32_t phase)
{
    switch (phase) {
    case POSE_PHASE_READY:            return APP_CFG_FSM_READY_MIN_MS;
    case POSE_PHASE_DESCEND_OR_FLEX:  return APP_CFG_FSM_DESCEND_MIN_MS;
    case POSE_PHASE_BOTTOM:           return APP_CFG_FSM_BOTTOM_MIN_MS;
    case POSE_PHASE_ASCEND_OR_EXTEND: return APP_CFG_FSM_ASCEND_MIN_MS;
    case POSE_PHASE_COMPLETE:         return APP_CFG_FSM_COMPLETE_MIN_MS;
    case POSE_PHASE_HOLD:             return APP_CFG_FSM_HOLD_MIN_MS;
    default:                          return 0u;
    }
}

/* 返回 1 表示确实发生了迁移。
 * 确认条件：当前阶段已停留「毫秒数」达标（而不是帧数）—— 本机推理 3~4 fps 波动，
 * 帧数门限会让「底部停 3 帧」在 710~1000 ms 之间漂移。 */
uint8_t pose_fsm_transition(pose_fsm_t *s, int32_t next)
{
    if (s->phase == next) {
        s->phase_frames++;
        return 0u;
    }
#if APP_CFG_EVAL_MULTI_FRAME_CONFIRM
    /* 时间门限 或 帧数兜底，满足任一即可迁移（兼容 3~4 fps 真机与 10 fps mock）。 */
    if (s->phase_ms < pose_fsm_min_ms(s->phase) &&
        s->phase_frames < APP_CFG_FSM_MIN_CONFIRM_FRAMES) {
        s->phase_frames++;
        return 0u;
    }
#endif
    /* 只有走完 READY -> ... -> BOTTOM -> ASCEND -> COMPLETE 才计一次。 */
    if (next == POSE_PHASE_COMPLETE &&
        s->phase == POSE_PHASE_ASCEND_OR_EXTEND &&
        s->bottom_seen != 0u) {
        s->rep_count++;
        s->counted = 1u;
        s->bottom_seen = 0u;
        /* 本次 rep 用时（离开 READY 到完成），供 UI 显示节奏。 */
        if (s->rep_start_ms != 0u && s->now_ms > s->rep_start_ms) {
            s->rep_ms = s->now_ms - s->rep_start_ms;
        }
        /* 只有完整走完一次才结算分数（PLANK 无 rep，按帧评分）。 */
        if (s->mode != WORKOUT_PLANK) {
            pf_settle_rep(s);
        }
    }
    if (next == POSE_PHASE_READY) {
        s->bottom_seen = 0u;
        s->bottom_min_angle = 0.0f;
        s->rep_start_ms = 0u;
        s->bottom_ms = 0u;
    } else if (s->phase == POSE_PHASE_READY && s->rep_start_ms == 0u) {
        s->rep_start_ms = s->now_ms;   /* 离开 READY：本次 rep 计时起点 */
    }
    s->phase = next;
    s->phase_frames = 1u;
    s->phase_ms = 0u;
    return 1u;
}

/* 错误累计分两套：
 *   error_mask —— 历史累计，参与评分与统计（一次训练里出现过就扣分）；
 *   warn_mask  —— 当前确认的错误，供 UI 单条提示（错误消失后自动清除）。
 * 「确认」= 同一错误连续存在 >= APP_CFG_EVAL_ERR_CONFIRM_MS，低帧率下单帧误检
 * 不会再直接扣分/弹提示。 */
void pose_fsm_accumulate(pose_fsm_t *s, pose_error_t e, const pose_features_t *feat)
{
    (void)feat;
    const uint32_t now = (s->now_ms != 0u) ? s->now_ms : s->last_ts_ms;
    for (uint32_t i = 0u; i < 9u; ++i) {
        const pose_error_t bit = (pose_error_t)(1u << i);
        if ((e & bit) != 0u) {
            if (s->err_since_ms[i] == 0u) {
                s->err_since_ms[i] = (now == 0u) ? 1u : now;   /* 0 保留为"未出现" */
                s->err_frames[i] = 1u;
            } else if (s->err_frames[i] < 255u) {
                s->err_frames[i]++;
            }
            /* 时间门限 或 连续帧数兜底，满足任一即确认。 */
            if ((now - s->err_since_ms[i]) >= APP_CFG_EVAL_ERR_CONFIRM_MS ||
                s->err_frames[i] >= APP_CFG_EVAL_ERR_CONFIRM_FRAMES) {
                s->error_mask |= bit;
                s->warn_mask |= bit;
                /* 只把「动作过程中」的错误算进本次 rep 的分：
                 * 站立/完成态的判定噪声、训练开始前的空帧都不计分。 */
                if (s->mode != WORKOUT_PLANK &&
                    (s->phase == POSE_PHASE_DESCEND_OR_FLEX ||
                     s->phase == POSE_PHASE_BOTTOM ||
                     s->phase == POSE_PHASE_ASCEND_OR_EXTEND)) {
                    s->rep_error_mask |= bit;
                }
            }
        } else {
            s->err_since_ms[i] = 0u;
            s->err_frames[i] = 0u;
            s->warn_mask &= ~bit;
        }
    }
    /* 平板支撑是静态动作、没有 rep，按历史错误实时算分；
     * 深蹲/俯卧撑的分数在 pf_settle_rep() 里按 rep 结算，这里不再改分。 */
    if (s->mode == WORKOUT_PLANK) {
        s->weakest_item = pose_rules_score(s->error_mask, s->scores, &s->score_overall);
    }
}

/* 方向判定改成速度门限（deg/s），与帧率无关。 */
uint8_t pose_fsm_falling(float prev, float now, uint32_t dt_ms)
{
    if (prev <= 0.0f || now <= 0.0f || dt_ms == 0u) {
        return 0u;
    }
    const float deg_per_s = (prev - now) * 1000.0f / (float)dt_ms;
    return (uint8_t)(deg_per_s > APP_CFG_EVAL_DIR_MIN_DEG_PER_S);
}

uint8_t pose_fsm_rising(float prev, float now, uint32_t dt_ms)
{
    if (prev <= 0.0f || now <= 0.0f || dt_ms == 0u) {
        return 0u;
    }
    const float deg_per_s = (now - prev) * 1000.0f / (float)dt_ms;
    return (uint8_t)(deg_per_s > APP_CFG_EVAL_DIR_MIN_DEG_PER_S);
}

void pose_fsm_init(pose_fsm_t *s, int32_t mode)
{
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->mode = (mode == WORKOUT_PUSHUP || mode == WORKOUT_PLANK) ? mode : WORKOUT_SQUAT;
    s->phase = POSE_PHASE_READY;
    s->scores[SCORE_ITEM_RANGE] = 100u;
    s->scores[SCORE_ITEM_ALIGNMENT] = 100u;
    s->scores[SCORE_ITEM_STABILITY] = 100u;
    s->score_overall = 100u;
    /* 还没有做过完整动作：最近一次 rep 的分先按满分显示（UI 不会一进页就 0 分）。 */
    s->last_overall = 100u;
    s->last_range = 100u;
    s->last_alignment = 100u;
    s->last_stability = 100u;
}

void pose_fsm_step(pose_fsm_t *s, const pose_features_t *feat, const pose_frame_t *frame)
{
    if (s == NULL || feat == NULL || frame == NULL) {
        return;
    }
    s->counted = 0u;

    /* ---- 帧间时间：3~4 fps 波动下，阶段停留与方向判定都以毫秒为准 ---- */
    uint32_t dt = 0u;
    if (s->last_ts_ms != 0u && frame->timestamp_ms > s->last_ts_ms) {
        dt = frame->timestamp_ms - s->last_ts_ms;
    } else if (s->last_ts_ms == 0u) {
        dt = APP_CFG_MOCK_FRAME_INTERVAL_MS;      /* 首帧给一个名义间隔 */
    }
    s->stale = (uint8_t)(dt > APP_CFG_EVAL_FRAME_GAP_MAX_MS);
    if (dt == 0u) {
        dt = 1u;
    }
    if (dt > APP_CFG_EVAL_FRAME_GAP_MAX_MS) {
        dt = APP_CFG_EVAL_FRAME_GAP_MAX_MS;       /* 掉帧时不让阶段时间一次性跳满 */
    }
    s->dt_ms = dt;
    s->now_ms = frame->timestamp_ms;
    s->phase_ms += dt;
    /* plank 自己维护 last_ts_ms（它用它累计 hold_ms），这里只更新其它动作。 */
    if (s->mode != WORKOUT_PLANK) {
        s->last_ts_ms = frame->timestamp_ms;
    }

    if (feat->valid == 0u) {
        s->low_confidence = 1u;
        pose_fsm_accumulate(s, POSE_ERR_KEYPOINT_LOST, feat);
        return;
    }
    s->low_confidence = 0u;
    if (s->mode == WORKOUT_PLANK) {
        pose_fsm_step_plank(s, feat, frame);
        return;
    }
    if (s->mode == WORKOUT_PUSHUP) {
        pose_fsm_step_pushup(s, feat);
    } else {
        pose_fsm_step_squat(s, feat);
    }
    /* BOTTOM 停留时长（供 UI 的"底部停留"与节奏评价使用）。 */
    if (s->phase == POSE_PHASE_BOTTOM) {
        s->bottom_ms += dt;
    }
}

void pose_fsm_fill_result(const pose_fsm_t *s, eval_result_t *out)
{
    if (s == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->mode = s->mode;
    out->phase = s->phase;
    out->rep_count = s->rep_count;
    out->hold_ms = s->hold_ms;
    out->pass_ratio = (s->total_frames == 0u) ? 0.0f :
                      (float)s->ok_frames / (float)s->total_frames;
    out->error_mask = s->error_mask;
    out->warn_mask = s->warn_mask;
    out->rep_ms = s->rep_ms;
    out->bottom_ms = s->bottom_ms;
    /* 关键关节角度（训练页按动作显示） */
    out->ang_main_deg = s->ang_main_deg;
    out->ang_left_deg = s->ang_left_deg;
    out->ang_right_deg = s->ang_right_deg;
    out->ang_aux_deg = s->ang_aux_deg;
    out->score_range = s->scores[SCORE_ITEM_RANGE];
    out->score_alignment = s->scores[SCORE_ITEM_ALIGNMENT];
    out->score_stability = s->scores[SCORE_ITEM_STABILITY];
    out->score_overall = s->score_overall;
    out->weakest_item = s->weakest_item;
    out->counted = s->counted;
    out->low_confidence = s->low_confidence;
    /* 最近一次 rep 的分（训练页显示这个）；还没有完整动作时给 100。 */
    if (s->mode == WORKOUT_PLANK) {
        /* 静态动作没有 rep：训练页直接显示当前按帧计算的分。 */
        out->last_score_overall = s->score_overall;
        out->last_score_range = s->scores[SCORE_ITEM_RANGE];
        out->last_score_alignment = s->scores[SCORE_ITEM_ALIGNMENT];
        out->last_score_stability = s->scores[SCORE_ITEM_STABILITY];
    } else if (s->scored_reps > 0u) {
        out->last_score_overall = s->last_overall;
        out->last_score_range = s->last_range;
        out->last_score_alignment = s->last_alignment;
        out->last_score_stability = s->last_stability;
    } else {
        out->last_score_overall = 100u;
        out->last_score_range = 100u;
        out->last_score_alignment = 100u;
        out->last_score_stability = 100u;
    }
    out->scored_reps = (uint8_t)((s->scored_reps > 255u) ? 255u : s->scored_reps);
}
