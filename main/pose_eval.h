/*
 * pose_eval.h —— 姿态评估对外主接口（任务 D，纯 C）
 *
 * 固定接口：输入 pose_frame_t，输出 eval_result_t（见 app_contract.md 第 3 节）。
 * 内部串联 filter -> features -> fsm -> rules，全部为纯 C，
 * 可在 PC 上用 gcc -std=c11 -Wall -Wextra -lm 单独编译测试。
 *
 * 本文件不依赖事件总线；事件投递由 IDF 侧的生产者适配层完成。
 */
#ifndef POSE_EVAL_H
#define POSE_EVAL_H

#include <stdint.h>
#include "app_types.h"
#include "pose_filter.h"
#include "pose_fsm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int32_t  mode;             /* workout_mode_t */
    float    height_cm;        /* 用户在 UI 输入的站立身高 */
    uint8_t  height_user_set;  /* 0 表示未输入，将使用默认值并告警 */
    float    kp_score_min;     /* 0 = 用 app_config.h 的默认门限；消融时传 0.2/0.4 */
} pose_eval_config_t;

typedef struct {
    pose_filter_t filter;
    pose_fsm_t    fsm;
    pose_frame_t  prev_frame;
    uint8_t       has_prev;
    pose_error_t  prev_error_mask;
    uint32_t      prev_rep_count;
} pose_eval_t;

void pose_eval_init(pose_eval_t *e, int32_t mode, const pose_eval_config_t *cfg);

/*
 * 处理一帧。filtered_out 由调用方提供，作为滤波后的帧（可投递给 UI 画骨架）。
 * 返回 1 表示 out 已填充；0 表示参数非法。
 */
uint8_t pose_eval_process(pose_eval_t *e, const pose_frame_t *in,
                          pose_frame_t *filtered_out, eval_result_t *out);

/* 本帧新增的错误位；适配层据此投递 EVT_ERROR_DETECTED / EVT_POSTURE_WARN。 */
pose_error_t pose_eval_new_errors(const pose_eval_t *e);
/* 本帧是否新完成一次计数；适配层据此投递 EVT_REP_COUNTED / EVT_SET_COMPLETE。 */
uint8_t pose_eval_new_rep(const pose_eval_t *e);
/* 尺度标定告警：1 表示标定失败或用户未输入身高，由适配层打印一次。 */
uint8_t pose_eval_scale_warn(const pose_eval_t *e);

#ifdef __cplusplus
}
#endif

#endif /* POSE_EVAL_H */
