/*
 * pose_fsm_common.c —— FSM 通用骨架（任务 D，纯 C）
 * 多帧确认、计数抑制、评分汇总、结果填充、动作分派。
 */
#include "pose_fsm.h"

#include <string.h>
#include "app_config.h"
#include "pose_rules.h"

uint32_t pose_fsm_min_frames(int32_t phase)
{
    switch (phase) {
    case POSE_PHASE_READY:            return APP_CFG_FSM_READY_MIN_FRAMES;
    case POSE_PHASE_DESCEND_OR_FLEX:  return APP_CFG_FSM_DESCEND_MIN_FRAMES;
    case POSE_PHASE_BOTTOM:           return APP_CFG_FSM_BOTTOM_MIN_FRAMES;
    case POSE_PHASE_ASCEND_OR_EXTEND: return APP_CFG_FSM_ASCEND_MIN_FRAMES;
    case POSE_PHASE_COMPLETE:         return APP_CFG_FSM_COMPLETE_MIN_FRAMES;
    case POSE_PHASE_HOLD:             return APP_CFG_FSM_HOLD_MIN_FRAMES;
    default:                          return 0u;
    }
}

/* 返回 1 表示确实发生了迁移。 */
uint8_t pose_fsm_transition(pose_fsm_t *s, int32_t next)
{
    if (s->phase == next) {
        s->phase_frames++;
        return 0u;
    }
#if APP_CFG_EVAL_MULTI_FRAME_CONFIRM
    if (s->phase_frames < pose_fsm_min_frames(s->phase)) {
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
    }
    if (next == POSE_PHASE_READY) {
        s->bottom_seen = 0u;
        s->bottom_min_angle = 0.0f;
    }
    s->phase = next;
    s->phase_frames = 1u;
    return 1u;
}

void pose_fsm_accumulate(pose_fsm_t *s, pose_error_t e, const pose_features_t *feat)
{
    s->error_mask |= e;
    (void)feat;
    s->weakest_item = pose_rules_score(s->error_mask, s->scores, &s->score_overall);
}

uint8_t pose_fsm_falling(float prev, float now)
{
    return (uint8_t)(prev > 0.0f && now > 0.0f &&
                     (prev - now) > APP_CFG_EVAL_DIR_MIN_DEG);
}

uint8_t pose_fsm_rising(float prev, float now)
{
    return (uint8_t)(prev > 0.0f && now > 0.0f &&
                     (now - prev) > APP_CFG_EVAL_DIR_MIN_DEG);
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
}

void pose_fsm_step(pose_fsm_t *s, const pose_features_t *feat, const pose_frame_t *frame)
{
    if (s == NULL || feat == NULL || frame == NULL) {
        return;
    }
    s->counted = 0u;
    if (feat->valid == 0u) {
        s->low_confidence = 1u;
        pose_fsm_accumulate(s, POSE_ERR_KEYPOINT_LOST, feat);
        return;
    }
    s->low_confidence = 0u;
    switch (s->mode) {
    case WORKOUT_PUSHUP: pose_fsm_step_pushup(s, feat); break;
    case WORKOUT_PLANK:  pose_fsm_step_plank(s, feat, frame); break;
    default:             pose_fsm_step_squat(s, feat); break;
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
    out->score_range = s->scores[SCORE_ITEM_RANGE];
    out->score_alignment = s->scores[SCORE_ITEM_ALIGNMENT];
    out->score_stability = s->scores[SCORE_ITEM_STABILITY];
    out->score_overall = s->score_overall;
    out->weakest_item = s->weakest_item;
    out->counted = s->counted;
    out->low_confidence = s->low_confidence;
}
