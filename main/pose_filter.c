/*
 * pose_filter.c —— 关键点预处理流水线实现（任务 B，纯 C）
 * 所有门限均来自 app_config.h；本文件不出现业务魔法数字。
 */
#include "pose_filter.h"

#include <math.h>
#include <string.h>
#include "app_config.h"
#include "pose_features.h"

#define PF_EPS (1e-4f)

static float pf_eff_score_min(float override)
{
    return (override > 0.0f) ? override : APP_CFG_KP_SCORE_MIN;
}

static float pf_default_scale(void)
{
    /* 用户未输入身高时的默认尺度：假定人体占满 QVGA 画面高度。
     * 这是显式默认值，不是从关键点反推身高（见 app_contract.md 第 7 节）。 */
    return (float)APP_CFG_IMG_H_PX / APP_CFG_EVAL_HEIGHT_DEFAULT_CM;
}

void pose_filter_init(pose_filter_t *s, float height_cm, uint8_t user_set, float score_min)
{
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->score_min = (score_min > 0.0f) ? score_min : pf_eff_score_min(APP_CFG_EVAL_KP_SCORE_OVERRIDE);
    s->height_user_set = (uint8_t)(user_set != 0u && height_cm > 0.0f);
    s->height_cm = s->height_user_set ? height_cm : APP_CFG_EVAL_HEIGHT_DEFAULT_CM;
    s->scale_px_per_cm = pf_default_scale();
    s->scale_warn = (uint8_t)(s->height_user_set == 0u);
}

/* 相邻帧线性插值：用 last 与 prev 做线性外推；prev 不可用时保持 last。 */
static void pf_interpolate(pose_filter_t *s, uint32_t id, float *x, float *y, uint8_t *ok)
{
    if (*ok != 0u || s->last_ok[id] == 0u ||
        s->miss[id] >= APP_CFG_INTERP_MAX_FRAMES) {
        return;
    }
    float vx = s->last[id][0];
    float vy = s->last[id][1];
    if (s->prev_ok[id] != 0u) {
        vx = 2.0f * s->last[id][0] - s->prev[id][0];
        vy = 2.0f * s->last[id][1] - s->prev[id][1];
    }
    *x = vx;
    *y = vy;
    *ok = 1u;
}

/* 左右同类肢段长度比约束：超范围时把置信度较低一侧的相关点回退到上一帧。 */
static void pf_limb_constraint(const pose_frame_t *in, pose_filter_t *s,
                               float xy[APP_KP_COUNT][2], uint8_t ok[APP_KP_COUNT])
{
    static const uint32_t pairs[4][2][2] = {
        { { KP_L_SHOULDER, KP_L_ELBOW }, { KP_R_SHOULDER, KP_R_ELBOW } }, /* 上臂 */
        { { KP_L_ELBOW, KP_L_WRIST },   { KP_R_ELBOW, KP_R_WRIST } },     /* 前臂 */
        { { KP_L_HIP, KP_L_KNEE },      { KP_R_HIP, KP_R_KNEE } },        /* 大腿 */
        { { KP_L_KNEE, KP_L_ANKLE },    { KP_R_KNEE, KP_R_ANKLE } }       /* 小腿 */
    };
    for (uint32_t i = 0u; i < 4u; ++i) {
        const uint32_t a0 = pairs[i][0][0], a1 = pairs[i][0][1];
        const uint32_t b0 = pairs[i][1][0], b1 = pairs[i][1][1];
        if (ok[a0] == 0u || ok[a1] == 0u || ok[b0] == 0u || ok[b1] == 0u) {
            continue;
        }
        const float la = pf_dist(xy[a0][0], xy[a0][1], xy[a1][0], xy[a1][1]);
        const float lb = pf_dist(xy[b0][0], xy[b0][1], xy[b1][0], xy[b1][1]);
        if (la < PF_EPS || lb < PF_EPS) {
            continue;
        }
        const float ratio = la / lb;
        if (ratio >= APP_CFG_LIMB_RATIO_MIN && ratio <= APP_CFG_LIMB_RATIO_MAX) {
            continue;
        }
        /* 回退置信度较低的一侧 */
        const float sa = in->kp[a1].score;
        const float sb = in->kp[b1].score;
        const uint32_t *weak = (sa <= sb) ? pairs[i][0] : pairs[i][1];
        for (uint32_t k = 0u; k < 2u; ++k) {
            const uint32_t id = weak[k];
            if (s->last_ok[id] != 0u) {
                xy[id][0] = s->last[id][0];
                xy[id][1] = s->last[id][1];
            } else {
                ok[id] = 0u;
            }
        }
    }
}

/* 限幅：单帧位移超过 0.15 倍躯干长判为跳变，用上一帧值替代。 */
static void pf_jump_limit(pose_filter_t *s, const pose_frame_t *in,
                          float xy[APP_KP_COUNT][2], uint8_t ok[APP_KP_COUNT])
{
    if (ok[KP_L_SHOULDER] == 0u || ok[KP_R_SHOULDER] == 0u ||
        ok[KP_L_HIP] == 0u || ok[KP_R_HIP] == 0u) {
        return;
    }
    const float sh_x = (xy[KP_L_SHOULDER][0] + xy[KP_R_SHOULDER][0]) * 0.5f;
    const float sh_y = (xy[KP_L_SHOULDER][1] + xy[KP_R_SHOULDER][1]) * 0.5f;
    const float hip_x = (xy[KP_L_HIP][0] + xy[KP_R_HIP][0]) * 0.5f;
    const float hip_y = (xy[KP_L_HIP][1] + xy[KP_R_HIP][1]) * 0.5f;
    const float torso = pf_dist(sh_x, sh_y, hip_x, hip_y);
    if (torso < PF_EPS) {
        return;
    }
    const float limit = APP_CFG_JUMP_TORSO_RATIO * torso;
    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        if (ok[id] == 0u || s->jump_last_ok[id] == 0u) {
            continue;
        }
        const float d = pf_dist(s->jump_last[id][0], s->jump_last[id][1],
                                xy[id][0], xy[id][1]);
        if (d > limit) {
            xy[id][0] = s->jump_last[id][0];
            xy[id][1] = s->jump_last[id][1];
        }
    }
    /* 统一更新限幅历史，避免用已更新的值去比较后续关键点。 */
    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        s->jump_last[id][0] = xy[id][0];
        s->jump_last[id][1] = xy[id][1];
        s->jump_last_ok[id] = ok[id];
    }
    (void)in;
}

/* 5 帧滑动平均：窗口未满时只对已入窗的帧求均值。 */
static void pf_smooth(pose_filter_t *s, float xy[APP_KP_COUNT][2],
                      uint8_t ok[APP_KP_COUNT])
{
    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        s->hist[s->hist_pos][id][0] = xy[id][0];
        s->hist[s->hist_pos][id][1] = xy[id][1];
    }
    s->hist_pos = (s->hist_pos + 1u) % APP_CFG_SMOOTH_WINDOW_FRAMES;
    if (s->hist_len < APP_CFG_SMOOTH_WINDOW_FRAMES) {
        s->hist_len++;
    }
    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        if (ok[id] == 0u) {
            continue;
        }
        float sx = 0.0f, sy = 0.0f;
        for (uint32_t k = 0u; k < s->hist_len; ++k) {
            sx += s->hist[k][id][0];
            sy += s->hist[k][id][1];
        }
        xy[id][0] = sx / (float)s->hist_len;
        xy[id][1] = sy / (float)s->hist_len;
    }
}

/* READY 站立帧一次性标定：nose→双踝中点距离 / 用户身高，之后固定。 */
static void pf_calibrate(pose_filter_t *s, const pose_frame_t *in,
                         float xy[APP_KP_COUNT][2],
                         uint8_t ok[APP_KP_COUNT], int32_t phase_hint)
{
    if (s->scale_fixed != 0u || phase_hint != POSE_PHASE_READY) {
        return;
    }
    if (ok[KP_NOSE] == 0u || ok[KP_L_ANKLE] == 0u || ok[KP_R_ANKLE] == 0u) {
        return;
    }
    const float ax = (xy[KP_L_ANKLE][0] + xy[KP_R_ANKLE][0]) * 0.5f;
    const float ay = (xy[KP_L_ANKLE][1] + xy[KP_R_ANKLE][1]) * 0.5f;
    const float px = pf_dist(xy[KP_NOSE][0], xy[KP_NOSE][1], ax, ay);
    const float scale = px / s->height_cm;
    if (scale < APP_CFG_EVAL_SCALE_MIN_PX_PER_CM ||
        scale > APP_CFG_EVAL_SCALE_MAX_PX_PER_CM) {
        s->scale_warn = 1u;   /* 标定失败：沿用默认尺度，由上层打印告警 */
        return;
    }
    s->scale_px_per_cm = scale;
    s->scale_fixed = 1u;
    s->scale_warn = (uint8_t)(s->height_user_set == 0u);
    (void)in;
}

uint8_t pose_filter_run(pose_filter_t *s, const pose_frame_t *in,
                        pose_frame_t *out, int32_t phase_hint)
{
    if (s == NULL || in == NULL || out == NULL || in == out) {
        return 0u;
    }
    memcpy(out, in, sizeof(*out));

    /* 掉帧保护：本机推理 3~4 fps 且会偶发掉帧。两帧间隔超过上限时，
     * 上一帧的关键点已不能代表当前姿态 —— 清空插值计数与滑动窗口，
     * 避免把 1 秒前的点混进当前帧（会让角度突变、误判相位）。 */
    const uint32_t gap = (s->last_ts_ms != 0u && in->timestamp_ms > s->last_ts_ms)
                             ? (in->timestamp_ms - s->last_ts_ms) : 0u;
    if (gap > APP_CFG_EVAL_FRAME_GAP_MAX_MS) {
        memset(s->miss, 0, sizeof(s->miss));
        s->hist_len = 0u;
        s->hist_pos = 0u;
    }
    s->last_ts_ms = in->timestamp_ms;

    float xy[APP_KP_COUNT][2];
    uint8_t ok[APP_KP_COUNT];
    uint32_t valid = 0u;

    /* 步骤 1a：置信度剔除 */
    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        xy[id][0] = in->kp[id].x;
        xy[id][1] = in->kp[id].y;
#if APP_CFG_EVAL_GATE_ENABLED
        ok[id] = pf_kp_ok(in, id, s->score_min);
        if (ok[id] == 0u) {
            s->miss[id]++;
        } else {
            s->miss[id] = 0u;
        }
#else
        ok[id] = 1u;
        s->miss[id] = 0u;
#endif
    }

#if APP_CFG_EVAL_FILTER_ENABLED
#if APP_CFG_EVAL_INTERP_ENABLED
    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        pf_interpolate(s, id, &xy[id][0], &xy[id][1], &ok[id]);
    }
#endif
#if APP_CFG_EVAL_LIMB_ENABLED
    pf_limb_constraint(in, s, xy, ok);
#endif
#if APP_CFG_EVAL_JUMP_ENABLED
    pf_jump_limit(s, in, xy, ok);
#endif
#if APP_CFG_EVAL_SMOOTH_ENABLED
    pf_smooth(s, xy, ok);
#else
    s->hist_len = 0u;
    s->hist_pos = 0u;
#endif
#endif /* APP_CFG_EVAL_FILTER_ENABLED */

    /* 超过补帧上限的点显式标为不可用，下游跳过相关特征。 */
    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        if (ok[id] == 0u && s->miss[id] > APP_CFG_INTERP_MAX_FRAMES) {
            xy[id][0] = 0.0f;
            xy[id][1] = 0.0f;
        }
        out->kp[id].x = xy[id][0];
        out->kp[id].y = xy[id][1];
        if (ok[id] != 0u) {
            valid++;
        } else {
            out->kp[id].score = 0.0f;
        }
    }
    out->valid_kp_count = (uint8_t)valid;

    /* 尺度标定只做一次，禁止用关键点反推身高。 */
    pf_calibrate(s, in, xy, ok, phase_hint);

    /* 保存历史，供下一帧插值 / 限幅 / 滑动窗口使用。 */
    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        s->prev[id][0] = s->last[id][0];
        s->prev[id][1] = s->last[id][1];
        s->prev_ok[id] = s->last_ok[id];
        s->last[id][0] = xy[id][0];
        s->last[id][1] = xy[id][1];
        s->last_ok[id] = ok[id];
    }
    return 1u;
}

float pose_filter_scale(const pose_filter_t *s)
{
    return (s == NULL) ? pf_default_scale() : s->scale_px_per_cm;
}

uint8_t pose_filter_scale_fixed(const pose_filter_t *s)
{
    return (s == NULL) ? 0u : s->scale_fixed;
}

uint8_t pose_filter_scale_warn(const pose_filter_t *s)
{
    return (s == NULL) ? 1u : s->scale_warn;
}
