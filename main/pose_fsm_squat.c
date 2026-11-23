/*
 * pose_fsm_squat.c —— 深蹲状态迁移与错误检出（任务 D，纯 C，正面机位）
 * 相位判定：READY(--) -> DESCEND(膝角 < top-hyst) -> BOTTOM(< bottom)
 *          -> ASCEND(> bottom+hyst) -> COMPLETE(>= top-hyst，回到接近站立即计 1 次)。
 * 阈值见 app_config.h（2026-11-23 放宽到 145/115 并加 8° 滞回），
 * 判定与推理帧率（本机 3~4 fps 波动）无关。
 */
#include "pose_fsm.h"

#include "app_config.h"
#include "pose_rules.h"

/* 相位判定只用「膝角 + 滞回」，不再要求运动方向（falling/rising）、躯干倾角或
 * 髋点高度：
 *   - 4 fps 下相邻两帧角度经常接近，速度门限（7°/s）会随机失效 → 状态机卡住；
 *   - 真人自然的轻度前倾/髋部遮挡会让 trunk_tilt / hip_norm_y 判定过不去。
 * 防抖改由滞回（APP_CFG_FSM_HYST_DEG）承担：进入与离开用不同阈值。
 * 深度是否足够由 pose_rules 的幅度分项提示，不在这里拒绝计数。 */
void pose_fsm_step_squat(pose_fsm_t *s, const pose_features_t *feat)
{
    const float a = feat->knee_mean_deg;
    if (a <= 0.0f) {
        pose_fsm_accumulate(s, POSE_ERR_KEYPOINT_LOST, feat);
        s->prev_angle = a;
        return;
    }
    pose_fsm_accumulate(s, pose_rules_squat(feat, s->phase, s->bottom_min_angle), feat);

    /* 关键角度（训练页左列显示）：平均膝角 / 左膝 / 右膝 / 躯干倾角 */
    s->ang_main_deg = feat->knee_mean_deg;
    s->ang_left_deg = feat->knee_deg[PF_SIDE_L];
    s->ang_right_deg = feat->knee_deg[PF_SIDE_R];
    s->ang_aux_deg = feat->trunk_tilt_deg;

    const float top = APP_CFG_SQUAT_KNEE_TOP_MIN_DEG;
    const float bottom = APP_CFG_SQUAT_KNEE_BOTTOM_MAX_DEG;
    const float hyst = APP_CFG_FSM_HYST_DEG;

    switch (s->phase) {
    case POSE_PHASE_READY:
        /* 角度明显低于站立（top - hyst）就开始记一次下蹲。 */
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
            /* 没蹲到位就站回去了（回到接近站立）：提示幅度不足，不计次。 */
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
        /* 回升超过 bottom + hyst 才算开始上起（滞回避免底部抖动）。 */
        if (a > bottom + hyst) {
            pose_fsm_transition(s, POSE_PHASE_ASCEND_OR_EXTEND);
        } else {
            pose_fsm_transition(s, POSE_PHASE_BOTTOM);
        }
        break;
    case POSE_PHASE_ASCEND_OR_EXTEND:
        /* 回到接近站立（top - hyst）就计一次：真人 2D 膝角很少能 100% 伸直，
         * 用滞回下限当完成阈值，比死抠 >= top 更容易计到数。 */
        if (a >= top - hyst) {
            pose_fsm_transition(s, POSE_PHASE_COMPLETE);
        } else if (a < bottom) {
            pose_fsm_transition(s, POSE_PHASE_BOTTOM);     /* 中途又蹲下去 */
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
