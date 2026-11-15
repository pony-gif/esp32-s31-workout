/*
 * mock_pose_source.c —— 确定性合成姿态序列实现（契约层）
 *
 * 只使用标准 C 的 <string.h> 与两个契约头文件，不含任何 ESP-IDF / LVGL /
 * BSP / FreeRTOS 依赖，便于在 PC 上用 gcc -std=c11 -Wall -Wextra 编译运行。
 *
 * 所有数值常量均来自 app_config.h；本文件不出现业务魔法数字
 * （0/1、数组下标、循环增量等语言级字面量除外）。
 */
#include "mock_pose_source.h"

#include <string.h>

/* 一个阶段：阶段标识 + 该阶段持续的帧数。 */
typedef struct {
    int32_t  phase;
    uint32_t frames;
} mock_phase_t;

/* 深蹲与俯卧撑共用同一套状态迁移：READY → 下蹲/屈臂 → 底部 → 起身/伸展 → 完成。 */
static const mock_phase_t s_squat_phases[] = {
    { POSE_PHASE_READY,            APP_CFG_MOCK_READY_FRAMES },
    { POSE_PHASE_DESCEND_OR_FLEX,  APP_CFG_MOCK_DESCEND_FRAMES },
    { POSE_PHASE_BOTTOM,           APP_CFG_MOCK_BOTTOM_FRAMES },
    { POSE_PHASE_ASCEND_OR_EXTEND, APP_CFG_MOCK_ASCEND_FRAMES },
    { POSE_PHASE_COMPLETE,         APP_CFG_MOCK_COMPLETE_FRAMES },
};

static const mock_phase_t s_pushup_phases[] = {
    { POSE_PHASE_READY,            APP_CFG_MOCK_READY_FRAMES },
    { POSE_PHASE_DESCEND_OR_FLEX,  APP_CFG_MOCK_DESCEND_FRAMES },
    { POSE_PHASE_BOTTOM,           APP_CFG_MOCK_BOTTOM_FRAMES },
    { POSE_PHASE_ASCEND_OR_EXTEND, APP_CFG_MOCK_ASCEND_FRAMES },
    { POSE_PHASE_COMPLETE,         APP_CFG_MOCK_COMPLETE_FRAMES },
};

/* 平板支撑：READY → HOLD（长时间保持）→ COMPLETE。 */
static const mock_phase_t s_plank_phases[] = {
    { POSE_PHASE_READY,    APP_CFG_MOCK_READY_FRAMES },
    { POSE_PHASE_HOLD,     APP_CFG_MOCK_HOLD_FRAMES },
    { POSE_PHASE_COMPLETE, APP_CFG_MOCK_COMPLETE_FRAMES },
};

#define MOCK_PHASE_COUNT_SQUAT  (sizeof(s_squat_phases) / sizeof(s_squat_phases[0]))
#define MOCK_PHASE_COUNT_PLANK  (sizeof(s_plank_phases) / sizeof(s_plank_phases[0]))

static const mock_phase_t *mock_phases(int32_t mode, uint32_t *count)
{
    switch (mode) {
    case WORKOUT_PUSHUP:
        *count = (uint32_t)MOCK_PHASE_COUNT_SQUAT;
        return s_pushup_phases;
    case WORKOUT_PLANK:
        *count = (uint32_t)MOCK_PHASE_COUNT_PLANK;
        return s_plank_phases;
    case WORKOUT_SQUAT:
    default:
        *count = (uint32_t)MOCK_PHASE_COUNT_SQUAT;
        return s_squat_phases;
    }
}

uint32_t mock_pose_source_frame_count(int32_t mode)
{
    if (mode != WORKOUT_SQUAT && mode != WORKOUT_PUSHUP && mode != WORKOUT_PLANK) {
        return 0u;
    }
    uint32_t count = 0u;
    const mock_phase_t *phases = mock_phases(mode, &count);
    uint32_t total = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        total += phases[i].frames;
    }
    return total;
}

/* 归一化进度 [0,1]：阶段内第 local 帧（共 frames 帧）。 */
static float mock_progress(uint32_t local, uint32_t frames)
{
    if (frames <= 1u) {
        return 0.0f;
    }
    return (float)local / (float)(frames - 1u);
}

/* 是否处于「幅度已到位」的错误注入窗口。 */
static uint8_t mock_in_error_window(uint32_t local)
{
    const uint32_t begin = APP_CFG_MOCK_ERR_OFFSET_FRAMES;
    const uint32_t end   = begin + APP_CFG_MOCK_ERR_FRAMES;
    return (local >= begin && local < end) ? 1u : 0u;
}

/* 是否注入一次关键点丢失（每个动作固定在同一相对偏移）。 */
static uint8_t mock_in_lost_point_frame(uint32_t local)
{
    return (local == APP_CFG_MOCK_LOST_KP_OFFSET) ? 1u : 0u;
}

/*
 * 按幅度 progress 填充 COCO 17 点。
 * progress = 0 表示站立/撑起，1 表示动作底部（髋部下沉、手臂弯曲）。
 * 三个错误量 knee_valgus / trunk_shift / hip_raise 单位均为 px。
 */
static void mock_fill_pose(float progress, float knee_valgus, float trunk_shift,
                           float hip_raise, pose_frame_t *out)
{
    const float cx = APP_CFG_MOCK_CX_PX;
    const float shoulder_y = APP_CFG_MOCK_STAND_SHOULDER_Y_PX +
                             APP_CFG_MOCK_SHOULDER_DROP_PX * progress;
    const float hip_y = shoulder_y + APP_CFG_MOCK_TRUNK_LEN_PX + trunk_shift - hip_raise;
    const float squat  = APP_CFG_MOCK_SQUAT_HIP_DROP_PX * progress;
    const float leg_compress = (APP_CFG_MOCK_THIGH_LEN_PX + APP_CFG_MOCK_SHIN_LEN_PX) *
                               progress * APP_CFG_MOCK_LEG_COMPRESS_RATIO;
    const float knee_y  = hip_y + APP_CFG_MOCK_THIGH_LEN_PX + squat -
                          leg_compress * APP_CFG_MOCK_LEG_COMPRESS_RATIO;
    const float ankle_y = hip_y + APP_CFG_MOCK_THIGH_LEN_PX + APP_CFG_MOCK_SHIN_LEN_PX
                          + squat - leg_compress;
    const float nose_y  = shoulder_y - APP_CFG_MOCK_HEAD_OFFSET_PX;
    const float arm_factor = APP_CFG_MOCK_ARM_BASE_RATIO +
                             APP_CFG_MOCK_ARM_BEND_RATIO * progress;
    const float arm_y   = (APP_CFG_MOCK_UPPER_ARM_LEN_PX + APP_CFG_MOCK_FOREARM_LEN_PX) *
                          arm_factor;
    const float sh = APP_CFG_MOCK_SHOULDER_HALF_PX;
    const float hh = APP_CFG_MOCK_HIP_HALF_PX;
    const float arm_x = sh + APP_CFG_MOCK_SHOULDER_HALF_PX * APP_CFG_MOCK_ARM_SPREAD_RATIO;

    /* 先给所有点一个默认置信度，避免未赋值的点被误判为有效。 */
    for (uint32_t i = 0u; i < APP_KP_COUNT; ++i) {
        out->kp[i].score = APP_CFG_MOCK_KP_SCORE;
    }

    out->kp[KP_NOSE].x       = cx;
    out->kp[KP_NOSE].y       = nose_y;
    out->kp[KP_L_EYE].x      = cx - APP_CFG_MOCK_EYE_OFFSET_PX;
    out->kp[KP_L_EYE].y      = nose_y + APP_CFG_MOCK_EYE_DOWN_PX;
    out->kp[KP_R_EYE].x      = cx + APP_CFG_MOCK_EYE_OFFSET_PX;
    out->kp[KP_R_EYE].y      = nose_y + APP_CFG_MOCK_EYE_DOWN_PX;
    out->kp[KP_L_EAR].x      = cx - APP_CFG_MOCK_EAR_OFFSET_PX;
    out->kp[KP_L_EAR].y      = nose_y;
    out->kp[KP_R_EAR].x      = cx + APP_CFG_MOCK_EAR_OFFSET_PX;
    out->kp[KP_R_EAR].y      = nose_y;

    out->kp[KP_L_SHOULDER].x = cx - sh;
    out->kp[KP_L_SHOULDER].y = shoulder_y;
    out->kp[KP_R_SHOULDER].x = cx + sh;
    out->kp[KP_R_SHOULDER].y = shoulder_y;

    out->kp[KP_L_ELBOW].x    = cx - arm_x;
    out->kp[KP_L_ELBOW].y    = shoulder_y + APP_CFG_MOCK_UPPER_ARM_LEN_PX * arm_factor;
    out->kp[KP_R_ELBOW].x    = cx + arm_x;
    out->kp[KP_R_ELBOW].y    = out->kp[KP_L_ELBOW].y;
    out->kp[KP_L_WRIST].x    = cx - arm_x;
    out->kp[KP_L_WRIST].y    = shoulder_y + arm_y;
    out->kp[KP_R_WRIST].x    = cx + arm_x;
    out->kp[KP_R_WRIST].y    = out->kp[KP_L_WRIST].y;

    out->kp[KP_L_HIP].x      = cx - hh;
    out->kp[KP_L_HIP].y      = hip_y;
    out->kp[KP_R_HIP].x      = cx + hh;
    out->kp[KP_R_HIP].y      = hip_y;
    /* 膝内扣：左膝向右偏、右膝向左偏，形成 X 型腿。 */
    out->kp[KP_L_KNEE].x     = cx - hh + knee_valgus;
    out->kp[KP_L_KNEE].y     = knee_y;
    out->kp[KP_R_KNEE].x     = cx + hh - knee_valgus;
    out->kp[KP_R_KNEE].y     = knee_y;
    out->kp[KP_L_ANKLE].x    = cx - hh;
    out->kp[KP_L_ANKLE].y    = ankle_y;
    out->kp[KP_R_ANKLE].x    = cx + hh;
    out->kp[KP_R_ANKLE].y    = ankle_y;
}

void mock_pose_source_init(mock_pose_source_t *src, int32_t mode)
{
    if (src == NULL) {
        return;
    }
    memset(src, 0, sizeof(*src));
    if (mode != WORKOUT_SQUAT && mode != WORKOUT_PUSHUP && mode != WORKOUT_PLANK) {
        mode = WORKOUT_SQUAT;
    }
    src->mode = mode;
    src->total_frames = mock_pose_source_frame_count(mode);
}

void mock_pose_source_reset(mock_pose_source_t *src)
{
    if (src == NULL) {
        return;
    }
    src->frame_index = 0u;
    src->loop_index  = 0u;
}

uint8_t mock_pose_source_next(mock_pose_source_t *src, pose_frame_t *out)
{
    if (src == NULL || out == NULL || src->total_frames == 0u) {
        return 0u;
    }

    uint32_t phase_count = 0u;
    const mock_phase_t *phases = mock_phases(src->mode, &phase_count);

    /* 定位当前帧属于哪个阶段，以及阶段内偏移。 */
    uint32_t cursor = src->frame_index;
    int32_t  phase  = POSE_PHASE_READY;
    uint32_t local  = 0u;
    uint32_t frames = 1u;
    for (uint32_t i = 0u; i < phase_count; ++i) {
        if (cursor < phases[i].frames) {
            phase  = phases[i].phase;
            local  = cursor;
            frames = phases[i].frames;
            break;
        }
        cursor -= phases[i].frames;
    }

    /* 幅度曲线：下降段 0→1，底部保持 1，上升段 1→0，其余为 0。 */
    float progress = 0.0f;
    if (phase == POSE_PHASE_DESCEND_OR_FLEX) {
        progress = mock_progress(local, frames);
    } else if (phase == POSE_PHASE_BOTTOM) {
        progress = 1.0f;
    } else if (phase == POSE_PHASE_ASCEND_OR_EXTEND) {
        progress = 1.0f - mock_progress(local, frames);
    } else if (phase == POSE_PHASE_HOLD) {
        progress = 1.0f;
    } else {
        progress = 0.0f;
    }

    /* 典型错误：只在「幅度到位」的窗口注入，且每个动作注入不同类型。 */
    float knee_valgus = 0.0f;
    float trunk_shift = 0.0f;
    float hip_raise   = 0.0f;
    const uint8_t in_error = mock_in_error_window(local);
    const uint8_t error_phase = (phase == POSE_PHASE_BOTTOM || phase == POSE_PHASE_HOLD) ? 1u : 0u;
    if (in_error != 0u && error_phase != 0u) {
        if (src->mode == WORKOUT_SQUAT) {
            knee_valgus = APP_CFG_MOCK_KNEE_VALGUS_PX;   /* 膝内扣 */
        } else if (src->mode == WORKOUT_PUSHUP) {
            trunk_shift = APP_CFG_MOCK_TRUNK_SAG_PX;      /* 塌腰 */
        } else {
            hip_raise = APP_CFG_MOCK_HIP_RAISE_PX;        /* 撅臀 */
        }
    }

    memset(out, 0, sizeof(*out));
    mock_fill_pose(progress, knee_valgus, trunk_shift, hip_raise, out);

    /* 关键点丢失：固定帧把左腕置为无效点（score 低于门限且坐标 (0,0)）。 */
    uint8_t valid = (uint8_t)APP_KP_COUNT;
    if (mock_in_lost_point_frame(local) != 0u) {
        out->kp[KP_L_WRIST].x     = 0.0f;
        out->kp[KP_L_WRIST].y     = 0.0f;
        out->kp[KP_L_WRIST].score = APP_CFG_MOCK_KP_SCORE_LOST;
        valid--;
    }

    const uint32_t frame_id = src->loop_index * src->total_frames + src->frame_index + 1u;
    out->frame_id          = frame_id;
    out->timestamp_ms      = frame_id * APP_CFG_MOCK_FRAME_INTERVAL_MS;
    out->box_score         = APP_CFG_MOCK_BOX_SCORE;
    out->valid_kp_count    = valid;
    out->preprocess_us     = APP_CFG_MOCK_PREPROCESS_US;
    out->infer_us          = APP_CFG_MOCK_INFER_US;
    out->postprocess_us    = APP_CFG_MOCK_POSTPROCESS_US;

    /* 段末回绕，保证可无限循环重放且 frame_id 仍单调递增。 */
    src->frame_index++;
    if (src->frame_index >= src->total_frames) {
        src->frame_index = 0u;
        src->loop_index++;
    }
    return 1u;
}
