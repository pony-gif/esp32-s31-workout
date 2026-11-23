/*
 * pose_fsm_squat.c —— 深蹲状态迁移与错误检出（任务 D，纯 C，正面机位）
 * READY 膝角 >160 且躯干倾角 <15；BOTTOM 膝角 <95 且停留 >= APP_CFG_FSM_BOTTOM_MIN_MS；
 * COMPLETE 膝角 >160。阶段迁移由角度、髋点归一化高度与「角度变化速度(deg/s)」共同判定，
 * 与推理帧率无关（本机 3~4 fps 波动）。
 */
#include "pose_fsm.h"

#include "app_config.h"
#include "pose_rules.h"

void pose_fsm_step_squat(pose_fsm_t *s, const pose_features_t *feat)
{
    const float a = feat->knee_mean_deg;
    if (a <= 0.0f) {
        pose_fsm_accumulate(s, POSE_ERR_KEYPOINT_LOST, feat);
        s->prev_angle = a;
        return;
    }
    pose_fsm_accumulate(s, pose_rules_squat(feat, s->phase, s->bottom_min_angle), feat);

    /* 掉帧时不做方向判定（间隔过大，角度差不能代表速度）。 */
    const uint8_t falling = (s->stale != 0u) ? 0u : pose_fsm_falling(s->prev_angle, a, s->dt_ms);
    const uint8_t rising  = (s->stale != 0u) ? 0u : pose_fsm_rising(s->prev_angle, a, s->dt_ms);
    const float top = APP_CFG_SQUAT_KNEE_TOP_MIN_DEG;
    const float bottom = APP_CFG_SQUAT_KNEE_BOTTOM_MAX_DEG;

    switch (s->phase) {
    case POSE_PHASE_READY:
        if (a < top && falling != 0u &&
            feat->trunk_tilt_deg < APP_CFG_EVAL_SQUAT_READY_TRUNK_MAX_DEG) {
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
            /* 未到底部就回升：判为幅度不足，且不计一次有效次数。 */
            if (s->bottom_min_angle > APP_CFG_EVAL_SQUAT_RANGE_SHORT_MIN_DEG) {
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
            pose_fsm_transition(s, POSE_PHASE_BOTTOM);  /* 再次下蹲 */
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
