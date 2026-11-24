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

/* 相邻帧插值：丢点时**保持上一帧位置**，不做外推。
 * 早期实现用 2*last - prev 线性外推，在 3 fps + 快速动作时会过冲到画面外，
 * 用户看到的就是"关键点乱飞"；保持不动只是短暂停顿，观感可接受。 */
static void pf_interpolate(pose_filter_t *s, uint32_t id, float *x, float *y, uint8_t *ok)
{
    if (*ok != 0u || s->last_ok[id] == 0u ||
        s->miss[id] >= APP_CFG_INTERP_MAX_FRAMES) {
        return;
    }
    *x = s->last[id][0];
    *y = s->last[id][1];
    *ok = 1u;
}

/* 左右同类肢段长度比约束：**只做检测，绝不回退坐标**。
 * 早期实现把"较弱一侧"的坐标回退到上一帧 —— 但侧身/斜 45° 机位下左右肢的
 * 2D 投影长度天然差 30%~50%（近侧腿明显比远侧长），比值会持续超出
 * [0.80, 1.25]，于是那一侧的膝/踝被**每一帧都拉回旧值** → 用户看到
 * "某条腿的关键点卡在原地不动"。
 * 现在肢长比只用于评分（POSE_ERR_ASYMMETRY 走 knee_diff），坐标稳定性交给
 * 软限幅 + EMA。 */
static void pf_limb_constraint(const pose_frame_t *in, pose_filter_t *s,
                               float xy[APP_KP_COUNT][2], uint8_t ok[APP_KP_COUNT])
{
    (void)in;
    (void)s;
    (void)xy;
    (void)ok;
}

/* 软限幅：单帧位移超限时**沿目标方向截断**，而不是直接退回上一帧。
 * 早期实现是 `xy = jump_last`（整点替换）——一旦某个点被误判跳变，
 * 下一帧又和同一个旧值比较、又被替换，于是**永久钉死在旧位置**，
 * 这就是"关键点停在某处不动"的第二个来源。
 * 截断式限幅既能把速度压到合理范围，又保证点始终在朝正确方向移动。 */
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
        const float dx = xy[id][0] - s->jump_last[id][0];
        const float dy = xy[id][1] - s->jump_last[id][1];
        const float d = sqrt(dx * dx + dy * dy);
        if (d > limit) {
            const float k = limit / d;
            xy[id][0] = s->jump_last[id][0] + dx * k;
            xy[id][1] = s->jump_last[id][1] + dy * k;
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

/* 自适应 EMA + Hampel 离群剔除（本文件滤波链的最后一级，也是观感最关键的一级）。
 *
 * 固定 alpha 的矛盾：alpha 小 → 静止稳但快速动作拖影；alpha 大 → 跟手但静止抖。
 * 这里三个机制同时上：
 *   1) 离群剔除：|new - ema| > K × 该点近期典型偏差 + 最小像素 → 丢弃该帧该点，
 *      保持 ema 不变。挡住 YOLO 单帧错点，比"限幅拉回"更早、更彻底
 *      （限幅是拉回，错点会一直把你往错误方向拽；剔除是完全不信这一帧）。
 *   2) 速度自适应：用 |new - ema| / dt 估该点当前速度（px/s），
 *      静止 → alpha_min（强平滑，抹掉 ±5 px 抖动）；快速 → alpha_max（几乎直通）。
 *   3) 时间归一化：alpha 是"每 332 ms 一次"的系数，掉帧到 2 s 时同样的 alpha
 *      等于极强平滑 → 用 1-(1-a)^(dt/REF) 换算成等效值，掉帧时自动更跟手。
 */
static void pf_ema(pose_filter_t *s, float xy[APP_KP_COUNT][2], uint8_t ok[APP_KP_COUNT],
                   uint32_t dt_ms)
{
    if (dt_ms == 0u) {
        dt_ms = APP_CFG_FILTER_EMA_REF_MS;
    }
    const float dt_ratio = (float)dt_ms / (float)APP_CFG_FILTER_EMA_REF_MS;
    const float a_min = APP_CFG_FILTER_EMA_ALPHA_MIN;
    const float a_max = APP_CFG_FILTER_EMA_ALPHA_MAX;
    const float s_lo = APP_CFG_FILTER_STEP_LO_PX;
    const float s_hi = APP_CFG_FILTER_STEP_HI_PX;

    for (uint32_t id = 0u; id < APP_KP_COUNT; ++id) {
        if (ok[id] == 0u) {
            continue;   /* 本帧不可用的点保持上一次 EMA 值，下帧再继续 */
        }
        if (s->ema_ok[id] == 0u) {
            s->ema[id][0] = xy[id][0];
            s->ema[id][1] = xy[id][1];
            s->ema_ok[id] = 1u;
            s->ema_dev[id] = 0.0f;
            s->ema_dev_ok[id] = 0u;
            s->ema_reject[id] = 0u;
            continue;
        }

        const float dx = xy[id][0] - s->ema[id][0];
        const float dy = xy[id][1] - s->ema[id][1];
        const float dev = sqrtf(dx * dx + dy * dy);

        /* 1) Hampel 离群剔除（需要先有 2 帧以上的典型偏差估计）
         *    连续被拒超过 MAX_REJECT 帧 → 判定为"真实运动开始"，强制接受并重估典型偏差，
         *    否则会出现死锁：静止久了阈值很小，一运动就每帧被拒、ema 不动、dev 永远大。 */
        if (s->ema_dev_ok[id] != 0u) {
            const float thr = APP_CFG_FILTER_OUTLIER_K * s->ema_dev[id] +
                              APP_CFG_FILTER_OUTLIER_MIN_PX;
            if (dev > thr) {
                if (s->ema_reject[id] < APP_CFG_FILTER_OUTLIER_MAX_REJECT) {
                    s->ema_reject[id]++;
                    xy[id][0] = s->ema[id][0];   /* 丢弃本帧该点，保持平滑值 */
                    xy[id][1] = s->ema[id][1];
                    continue;                    /* 不更新 dev：别让单帧错点带偏典型偏差 */
                }
                /* 已被连续拒绝够多次：这次认为是真实运动，重置典型偏差后放行 */
                s->ema_dev[id] = dev;
                s->ema_reject[id] = 0;
            } else {
                s->ema_reject[id] = 0;
            }
        }

        /* 2) 速度自适应 alpha：用「每帧位移 px」分段（不用 px/s，见 app_config.h 说明） */
        float t = (dev - s_lo) / (s_hi - s_lo);
        if (t < 0.0f) { t = 0.0f; }
        if (t > 1.0f) { t = 1.0f; }
        float a = a_min + (a_max - a_min) * t;

        /* 3) 时间归一化：a_eff = 1 - (1-a)^(dt/REF)；
         *    dt = REF 时等于原 alpha，掉帧时自动增大（更跟手，不糊住）。 */
        a = 1.0f - powf(1.0f - a, dt_ratio);
        if (a < 0.05f) { a = 0.05f; }
        if (a > 1.0f)  { a = 1.0f; }

        s->ema[id][0] += a * dx;
        s->ema[id][1] += a * dy;
        xy[id][0] = s->ema[id][0];
        xy[id][1] = s->ema[id][1];

        /* 4) 更新该点的"典型偏差"（慢跟，0.7/0.3）：
         *    正常动作幅度变化时它会跟着变大，所以不会把深蹲误判成离群。 */
        if (s->ema_dev_ok[id] == 0u) {
            s->ema_dev[id] = dev;
            s->ema_dev_ok[id] = 1u;
        } else {
            s->ema_dev[id] = 0.7f * s->ema_dev[id] + 0.3f * dev;
        }
    }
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
        /* EMA 历史也作废：否则会拿 1 秒前的旧位置继续做平滑，
         * 表现为"人已经动了，骨架还挂在原处慢慢追"。 */
        memset(s->ema_ok, 0, sizeof(s->ema_ok));
        memset(s->ema_dev_ok, 0, sizeof(s->ema_dev_ok));
        memset(s->ema_reject, 0, sizeof(s->ema_reject));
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
#if APP_CFG_EVAL_EMA_ENABLED
    /* EMA 放在限幅之后：先把单帧跳变截断，再做时间平滑，
     * 两者串联才能在 3~4 fps 下既稳又不"钉死"。
     * 传入本帧间隔 gap：alpha 要按 dt 做时间归一化，掉帧时自动更跟手。 */
    pf_ema(s, xy, ok, gap);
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
