/*
 * pose_eval.c —— 评估主流程（任务 D，纯 C）
 * filter -> features -> fsm -> rules -> eval_result_t
 */
#include "pose_eval.h"

#include <string.h>
#include "app_config.h"
#include "pose_features.h"

void pose_eval_init(pose_eval_t *e, int32_t mode, const pose_eval_config_t *cfg)
{
    if (e == NULL) {
        return;
    }
    memset(e, 0, sizeof(*e));
    const float height = (cfg == NULL) ? 0.0f : cfg->height_cm;
    const uint8_t user_set = (cfg == NULL) ? 0u : cfg->height_user_set;
    const float score_min = (cfg == NULL) ? 0.0f : cfg->kp_score_min;
    pose_filter_init(&e->filter, height, user_set, score_min);
    pose_fsm_init(&e->fsm, (cfg == NULL) ? mode : cfg->mode);
}

uint8_t pose_eval_process(pose_eval_t *e, const pose_frame_t *in,
                          pose_frame_t *filtered_out, eval_result_t *out)
{
    if (e == NULL || in == NULL || filtered_out == NULL || out == NULL ||
        in == filtered_out) {
        return 0u;
    }
    e->prev_error_mask = e->fsm.error_mask;
    e->prev_rep_count = e->fsm.rep_count;

    if (pose_filter_run(&e->filter, in, filtered_out, e->fsm.phase) == 0u) {
        return 0u;
    }

    pose_features_t feat;
    const uint8_t feat_ok = pose_features_compute(filtered_out, e->filter.score_min,
                                                  pose_filter_scale(&e->filter),
                                                  e->has_prev ? &e->prev_frame : NULL,
                                                  &feat);
    if (feat_ok == 0u || filtered_out->valid_kp_count < APP_CFG_EVAL_MIN_VALID_KP) {
        feat.valid = 0u;
    }

    pose_fsm_step(&e->fsm, &feat, filtered_out);
    pose_fsm_fill_result(&e->fsm, out);

    e->prev_frame = *filtered_out;
    e->has_prev = 1u;
    return 1u;
}

pose_error_t pose_eval_new_errors(const pose_eval_t *e)
{
    if (e == NULL) {
        return 0u;
    }
    return (pose_error_t)(e->fsm.error_mask & ~e->prev_error_mask);
}

uint8_t pose_eval_new_rep(const pose_eval_t *e)
{
    if (e == NULL) {
        return 0u;
    }
    return (uint8_t)(e->fsm.rep_count > e->prev_rep_count);
}

uint8_t pose_eval_scale_warn(const pose_eval_t *e)
{
    return (e == NULL) ? 0u : pose_filter_scale_warn(&e->filter);
}
