/*
 * pose_fsm_pushup.c —— 俯卧撑状态迁移与错误检出（任务 D，纯 C）
 * READY 肘角 >155；BOTTOM 肘角 <95 且持续 >=3 帧；COMPLETE 肘角 >155。
 * 正面机位肘部易被躯干遮挡：按左右侧可用性自动选侧，单侧可用时只用该侧
 * 并在结果里标记；两侧均不可用输出「关键点丢失」并提示调整机位，
 * 禁止用零坐标硬算。
 */
#include "pose_fsm.h"

#include "app_config.h"
#include "pose_rules.h"

void pose_fsm_step_pushup(pose_fsm_t *s, const pose_features_t *feat)
{
    const float a = feat->elbow_mean_deg;
    if (a <= 0.0f) {
        s->single_side = 0u;
        s->error_mask |= POSE_ERR_CAMERA_OFFSET;   /* 提示调整机位 */
        pose_fsm_accumulate(s, POSE_ERR_KEYPOINT_LOST, feat);
        s->prev_angle = a;
        return;
    }
    uint8_t single = 0u;
    const pose_error_t e = pose_rules_pushup(feat, s->phase,
                                             s->bottom_min_angle, &single);
    s->single_side = single;
    pose_fsm_accumulate(s, e, feat);

    /* 掉帧时不做方向判定（间隔过大，角度差不能代表速度）。 */
    const uint8_t falling = (s->stale != 0u) ? 0u : pose_fsm_falling(s->prev_angle, a, s->dt_ms);
    const uint8_t rising  = (s->stale != 0u) ? 0u : pose_fsm_rising(s->prev_angle, a, s->dt_ms);
    const float top = APP_CFG_PUSHUP_ELBOW_TOP_MIN_DEG;
    const float bottom = APP_CFG_PUSHUP_ELBOW_BOTTOM_MAX_DEG;

    switch (s->phase) {
    case POSE_PHASE_READY:
        if (a < top && falling != 0u) {
            pose_fsm_transition(s, POSE_PHASE_DESCEND_OR_FLEX);
        } else {
            pose_fsm_transition(s, POSE_PHASE_READY);
        }
        break;
    case POSE_PHASE_DESCEND_OR_FLEX:
        if (s->bottom_min_angle <= 0.0f || a < s->bottom_min_angle) {
            s->bottom_min_angle = a;
        }
        if (a < bottom) {
            s->bottom_seen = 1u;
            pose_fsm_transition(s, POSE_PHASE_BOTTOM);
        } else if (a >= top && rising != 0u) {
            /* 未到底部就回升：判为下放不足，且不计一次有效次数。 */
            if (s->bottom_min_angle > APP_CFG_EVAL_PUSHUP_RANGE_SHORT_MIN_DEG) {
                pose_fsm_accumulate(s, POSE_ERR_RANGE_SHORT, feat);
            }
            pose_fsm_transition(s, POSE_PHASE_READY);
        } else {
            pose_fsm_transition(s, POSE_PHASE_DESCEND_OR_FLEX);
        }
        break;
    case POSE_PHASE_BOTTOM:
        if (a < s->bottom_min_angle || s->bottom_min_angle <= 0.0f) {
            s->bottom_min_angle = a;
        }
        if (a > bottom && rising != 0u) {
            pose_fsm_transition(s, POSE_PHASE_ASCEND_OR_EXTEND);
        } else {
            pose_fsm_transition(s, POSE_PHASE_BOTTOM);
        }
        break;
    case POSE_PHASE_ASCEND_OR_EXTEND:
        if (a > top && feat->hip_norm_y < APP_CFG_EVAL_STAND_HIP_NORM_MAX) {
            pose_fsm_transition(s, POSE_PHASE_COMPLETE);
        } else if (a < bottom && falling != 0u) {
            pose_fsm_transition(s, POSE_PHASE_BOTTOM);
        } else {
            pose_fsm_transition(s, POSE_PHASE_ASCEND_OR_EXTEND);
        }
        break;
    case POSE_PHASE_COMPLETE:
    default:
        pose_fsm_transition(s, POSE_PHASE_READY);
        break;
    }
    s->prev_angle = a;
}
