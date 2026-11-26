/*
 * pose_rules.h —— 三动作错误规则与评分权重（任务 D，纯 C）
 *
 * 扣分权重全部集中在本文件，便于验证集标定；门限本身来自 app_config.h。
 * 分项满分：幅度 APP_CFG_EVAL_W_RANGE / 对线 APP_CFG_EVAL_W_ALIGNMENT /
 * 稳定 APP_CFG_EVAL_W_STABILITY，综合分按三者加权。
 *
 * 纯 C 头文件，static inline 实现，不依赖任何板级头文件。
 */
#ifndef POSE_RULES_H
#define POSE_RULES_H

#include <stdint.h>
#include "app_types.h"
#include "app_config.h"
#include "pose_features.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    pose_error_t bit;
    uint8_t range_penalty;
    uint8_t alignment_penalty;
    uint8_t stability_penalty;
} pose_penalty_t;

/* 按错误掩码计算三分项（各 0~100）与综合分，返回最低分项 score_item_t。
 * 扣分表放在函数内部，避免每个 include 本头的文件都产生一份未使用静态变量。 */
static inline uint8_t pose_rules_score(pose_error_t mask,
                                       uint8_t scores[3], uint8_t *overall)
{
    /* 命中错误码 -> 三个分项扣分（0~100）。标定只改这张表。 */
    static const pose_penalty_t table[] = {
        { POSE_ERR_KNEE_VALGUS,   0u, APP_CFG_EVAL_PENALTY_MAJOR,   APP_CFG_EVAL_PENALTY_MINOR },
        { POSE_ERR_RANGE_SHORT,   APP_CFG_EVAL_PENALTY_MAJOR, 0u, 0u },
        { POSE_ERR_TRUNK_LEAN,    0u, APP_CFG_EVAL_PENALTY_MAJOR,  APP_CFG_EVAL_PENALTY_MINOR },
        { POSE_ERR_ASYMMETRY,     0u, APP_CFG_EVAL_PENALTY_MINOR,  APP_CFG_EVAL_PENALTY_MAJOR },
        { POSE_ERR_SAG,           APP_CFG_EVAL_PENALTY_MINOR, APP_CFG_EVAL_PENALTY_MAJOR, 0u },
        { POSE_ERR_HIP_RAISE,     APP_CFG_EVAL_PENALTY_MINOR, APP_CFG_EVAL_PENALTY_MAJOR, 0u },
        { POSE_ERR_ARM_ABDUCTION, 0u, APP_CFG_EVAL_PENALTY_MINOR,  APP_CFG_EVAL_PENALTY_MINOR },
        { POSE_ERR_KEYPOINT_LOST, APP_CFG_EVAL_PENALTY_KP_LOST,
                                  APP_CFG_EVAL_PENALTY_KP_LOST, APP_CFG_EVAL_PENALTY_KP_LOST },
        { POSE_ERR_CAMERA_OFFSET, 0u, APP_CFG_EVAL_PENALTY_MINOR, 0u }
    };
    const uint32_t table_len = (uint32_t)(sizeof(table) / sizeof(table[0]));

    scores[SCORE_ITEM_RANGE]     = 100u;
    scores[SCORE_ITEM_ALIGNMENT] = 100u;
    scores[SCORE_ITEM_STABILITY] = 100u;
    for (uint32_t i = 0u; i < table_len; ++i) {
        if ((mask & table[i].bit) == 0u) {
            continue;
        }
        const uint8_t p[3] = {
            table[i].range_penalty,
            table[i].alignment_penalty,
            table[i].stability_penalty
        };
        for (uint32_t s = 0u; s < 3u; ++s) {
            if (p[s] >= scores[s]) {
                scores[s] = 0u;
            } else {
                scores[s] = (uint8_t)(scores[s] - p[s]);
            }
        }
    }
    const uint32_t sum = (uint32_t)scores[SCORE_ITEM_RANGE] * APP_CFG_EVAL_W_RANGE +
                         (uint32_t)scores[SCORE_ITEM_ALIGNMENT] * APP_CFG_EVAL_W_ALIGNMENT +
                         (uint32_t)scores[SCORE_ITEM_STABILITY] * APP_CFG_EVAL_W_STABILITY;
    *overall = (uint8_t)(sum / 100u);
    uint8_t weakest = SCORE_ITEM_RANGE;
    if (scores[SCORE_ITEM_ALIGNMENT] < scores[weakest]) { weakest = SCORE_ITEM_ALIGNMENT; }
    if (scores[SCORE_ITEM_STABILITY] < scores[weakest]) { weakest = SCORE_ITEM_STABILITY; }
    return weakest;
}

/* 深蹲错误规则。phase 用于「BOTTOM 最小膝角 > 门限」判幅度不足。 */
static inline pose_error_t pose_rules_squat(const pose_features_t *f, int32_t phase,
                                            float bottom_min_knee_deg)
{
    pose_error_t e = 0u;
    if (f->knee_mean_deg <= 0.0f) {
        return POSE_ERR_KEYPOINT_LOST;
    }
    if (f->knee_valgus_ratio > APP_CFG_EVAL_SQUAT_VALGUS_RATIO) { e |= POSE_ERR_KNEE_VALGUS; }
    if (f->trunk_tilt_deg > APP_CFG_EVAL_SQUAT_TRUNK_LEAN_MAX_DEG) { e |= POSE_ERR_TRUNK_LEAN; }
    if (f->side_ok[PF_SIDE_L] != 0u && f->side_ok[PF_SIDE_R] != 0u &&
        f->knee_diff_deg > APP_CFG_EVAL_SQUAT_ASYMMETRY_MAX_DEG) {
        e |= POSE_ERR_ASYMMETRY;
    }
    /* 这里曾经有一条 RANGE_SHORT 判定：
     *     if (phase == BOTTOM && bottom_min_knee_deg > RANGE_SHORT_MIN) ...
     * 它永远不成立 —— 进入 BOTTOM 的前提就是膝角 < BOTTOM_MAX，而 BOTTOM_MAX
     * 与 RANGE_SHORT_MIN 是同一个值(115)，所以进了 BOTTOM 时 bottom_min 必然 <=115。
     * 「幅度不足」真正由 pose_fsm_squat.c 在「没蹲到位就站回去」的那一刻判定
     * （那一刻 phase 还停在 DESCEND，规则层看不到），此处删除以免误导。
     * 参数保留以便将来若两阈值分离时可复用。 */
    (void)phase;
    (void)bottom_min_knee_deg;
    return e;
}

/*
 * 俯卧撑错误规则。两侧按 side_ok 选可用侧；单侧可用时置 single_side=1，
 * 两侧都不可用直接返回「关键点丢失」（提示调整机位），禁止用零坐标硬算。
 */
static inline pose_error_t pose_rules_pushup(const pose_features_t *f, int32_t phase,
                                             float bottom_min_elbow_deg,
                                             uint8_t *single_side)
{
    *single_side = 0u;
    if (f->elbow_mean_deg <= 0.0f) {
        return POSE_ERR_KEYPOINT_LOST;
    }
    if ((f->elbow_deg[PF_SIDE_L] > 0.0f) != (f->elbow_deg[PF_SIDE_R] > 0.0f)) {
        *single_side = 1u;
    }
    pose_error_t e = 0u;
    if (f->collinear_dev_deg > APP_CFG_EVAL_PUSHUP_COLLINEAR_MAX_DEG) {
        /* 髋点在肩—踝连线下方为塌腰，上方为撅臀。 */
        if (f->hip_side > 0) { e |= POSE_ERR_SAG; }
        else                 { e |= POSE_ERR_HIP_RAISE; }
    }
    if (f->arm_abduction_deg > APP_CFG_EVAL_PUSHUP_ARM_ABD_MAX_DEG) { e |= POSE_ERR_ARM_ABDUCTION; }
    if (*single_side == 0u &&
        f->elbow_diff_deg > APP_CFG_EVAL_PUSHUP_ASYMMETRY_MAX_DEG) {
        e |= POSE_ERR_ASYMMETRY;
    }
    /* 与深蹲同理：曾有的 RANGE_SHORT 判定恒不成立（进 BOTTOM 时 bottom_min 必然
     * <= BOTTOM_MAX），真正判定在 pose_fsm_pushup.c 的「没下放到位就撑起来」那一刻。 */
    (void)phase;
    (void)bottom_min_elbow_deg;
    return e;
}

/* 平板支撑错误规则；合格帧由 collinear_dev_deg 判定，见 pose_fsm_plank.c。 */
static inline pose_error_t pose_rules_plank(const pose_features_t *f)
{
    pose_error_t e = 0u;
    if (f->hip_line_offset_norm > APP_CFG_EVAL_PLANK_HIP_OFFSET_MAX_NORM) {
        if (f->hip_side > 0) { e |= POSE_ERR_SAG; }
        else                 { e |= POSE_ERR_HIP_RAISE; }
    }
    if (f->nose_offset_norm > APP_CFG_EVAL_PLANK_NOSE_OFFSET_MAX_NORM) {
        e |= POSE_ERR_TRUNK_LEAN;  /* 低头：复用躯干姿态错误位，UI 显示 trunk lean */
    }
    if (f->collinear_dev_deg <= 0.0f) {
        e |= POSE_ERR_KEYPOINT_LOST;
    }
    return e;
}

static inline uint8_t pose_rules_plank_frame_ok(const pose_features_t *f)
{
    return (uint8_t)(f->valid != 0u &&
                     f->collinear_dev_deg > 0.0f &&
                     f->collinear_dev_deg < APP_CFG_EVAL_PLANK_COLLINEAR_OK_MAX_DEG &&
                     f->hip_line_offset_norm <= APP_CFG_EVAL_PLANK_HIP_OFFSET_MAX_NORM);
}

#ifdef __cplusplus
}
#endif

#endif /* POSE_RULES_H */
