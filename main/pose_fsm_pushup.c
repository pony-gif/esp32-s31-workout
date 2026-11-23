/*
 * pose_fsm_pushup.c —— 俯卧撑状态迁移与错误检出（任务 D，纯 C）
 * 相位判定：READY(肘角 >= top) -> DESCEND(< top-hyst) -> BOTTOM(< bottom)
 *          -> ASCEND(> bottom+hyst) -> COMPLETE(>= top)；阈值见 app_config.h
 *          （2026-11-23 放宽到 145/110 + 8° 滞回，与深蹲同策略）。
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

    /* 关键角度（训练页左列显示）：平均肘角 / 左肘 / 右肘 / 躯干共线偏差 */
    s->ang_main_deg = feat->elbow_mean_deg;
    s->ang_left_deg = feat->elbow_deg[PF_SIDE_L];
    s->ang_right_deg = feat->elbow_deg[PF_SIDE_R];
    s->ang_aux_deg = feat->collinear_dev_deg;

    /* 与深蹲同策略：只用「肘角 + 滞回」判相位，不再要求运动方向/髋高
     * （4 fps 下速度门限会随机失效，髋点又常被躯干遮挡）。 */
    const float top = APP_CFG_PUSHUP_ELBOW_TOP_MIN_DEG;
    const float bottom = APP_CFG_PUSHUP_ELBOW_BOTTOM_MAX_DEG;
    const float hyst = APP_CFG_FSM_HYST_DEG;

    switch (s->phase) {
    case POSE_PHASE_READY:
        if (a < top - hyst) {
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
        } else if (a >= top - hyst) {
            /* 未到底部就起来（回到接近伸直）：判下放不足，且不计一次有效次数。 */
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
        if (a > bottom + hyst) {
            pose_fsm_transition(s, POSE_PHASE_ASCEND_OR_EXTEND);
        } else {
            pose_fsm_transition(s, POSE_PHASE_BOTTOM);
        }
        break;
    case POSE_PHASE_ASCEND_OR_EXTEND:
        /* 回到接近伸直（top - hyst）即计一次，理由同深蹲。 */
        if (a >= top - hyst) {
            pose_fsm_transition(s, POSE_PHASE_COMPLETE);
        } else if (a < bottom) {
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
