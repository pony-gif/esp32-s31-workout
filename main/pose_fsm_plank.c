/*
 * pose_fsm_plank.c —— 平板支撑 HOLD 单状态与持续计时（任务 D，纯 C，侧面优先）
 * 输出保持时长、合格率（合格帧 / 总帧）、最长连续合格时长、最低分项。
 * 合格帧：躯干共线偏差角 <10 度且髋点偏移不超限。
 */
#include "pose_fsm.h"

#include "app_config.h"
#include "pose_rules.h"

void pose_fsm_step_plank(pose_fsm_t *s, const pose_features_t *feat,
                         const pose_frame_t *frame)
{
    pose_fsm_transition(s, POSE_PHASE_HOLD);

    uint32_t dt_ms = 0u;
    if (s->last_ts_ms != 0u && frame->timestamp_ms >= s->last_ts_ms) {
        dt_ms = frame->timestamp_ms - s->last_ts_ms;
    }
    s->last_ts_ms = frame->timestamp_ms;
    s->hold_ms += dt_ms;
    s->total_frames++;

    /* 关键角度（训练页左列显示）：躯干共线偏差 / 髋偏移(归一化x100) / 躯干倾角 */
    s->ang_main_deg = feat->collinear_dev_deg;
    s->ang_left_deg = feat->hip_line_offset_norm * 100.0f;
    s->ang_right_deg = feat->trunk_tilt_deg;
    s->ang_aux_deg = 0.0f;

    const uint8_t ok = pose_rules_plank_frame_ok(feat);
    if (ok != 0u) {
        s->ok_frames++;
        s->cur_streak_ms += dt_ms;
        if (s->cur_streak_ms > s->best_streak_ms) {
            s->best_streak_ms = s->cur_streak_ms;
        }
    } else {
        s->cur_streak_ms = 0u;
    }

    pose_fsm_accumulate(s, pose_rules_plank(feat), feat);
    s->prev_angle = feat->collinear_dev_deg;
}
