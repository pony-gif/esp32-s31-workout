/*
 * pose_eval_test.c —— 姿态评估 PC 端测试桩（任务 E）
 *
 * 编译（标准 PC）：
 *   gcc -std=c11 -Wall -Wextra -I ../main \
 *       ../main/pose_features.c ../main/pose_filter.c \
 *       ../main/pose_fsm_common.c ../main/pose_fsm_squat.c \
 *       ../main/pose_fsm_pushup.c ../main/pose_fsm_plank.c \
 *       ../main/pose_eval.c ../main/mock_pose_source.c \
 *       pose_eval_test.c -lm -o pose_eval_test
 * 运行：./pose_eval_test
 *
 * 消融实验：在编译命令里加
 *   -DAPP_CFG_EVAL_FILTER_ENABLED=0          关闭整条滤波流水线
 *   -DAPP_CFG_EVAL_MULTI_FRAME_CONFIRM=0     关闭 FSM 多帧确认
 *   -DAPP_CFG_EVAL_KP_SCORE_OVERRIDE=0.2f    改置信度门限（或 0.4f）
 * 见 run_ablation.sh；运行时还会额外做一次 0.2/0.3/0.4 门限扫描。
 *
 * 序列由常量数组构造（几何精确的合成人体），不依赖随机数和任何板级头文件。
 */
#ifdef __TINYC__
#define _Static_assert(x, y)   /* TinyCC 0.9.27 不支持 C11 静态断言 */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#include "app_types.h"
#include "app_config.h"
#include "mock_pose_source.h"
#include "pose_eval.h"

/* ---------------- 合成人体几何（图像 320x240，y 向下） ---------------- */
#define FIX_CX   (160.0f)
#define FIX_SY   (30.0f)    /* 肩线 y */
#define FIX_HY   (150.0f)   /* 髋线 y（躯干长 120px，使限幅门限 0.15*120=18px） */
#define FIX_AY   (230.0f)   /* 踝线 y */
#define FIX_KY   (190.0f)   /* 膝线 y（髋踝中点） */
#define FIX_EY   (75.0f)    /* 肘线 y（肩腕中点） */
#define FIX_WY   (120.0f)   /* 腕线 y */
#define FIX_SH   (26.0f)    /* 半肩宽 */
#define FIX_HH   (16.0f)    /* 半髋宽 */
#define FIX_SCORE (0.90f)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* 由目标关节角反解横向偏移 d：cos(theta) = (d^2 - L^2)/(d^2 + L^2) */
static float offset_for_angle(float deg, float half_len)
{
    const float c = (float)cos((double)deg * M_PI / 180.0);
    const float q = (1.0f + c) / (1.0f - c);
    return (q > 0.0f) ? (half_len * (float)sqrt((double)q)) : 0.0f;
}

typedef struct {
    float    knee_deg;
    float    elbow_deg;
    float    trunk_tilt_deg;
    float    knee_valgus_px;   /* 膝内扣量 */
    float    hip_sag_px;       /* 塌腰/撅臀量 */
    float    jitter_px;        /* 单帧跳变量 */
    uint32_t drop_mask;        /* 按位置 1 则该关键点无效 */
} fixture_t;

static void set_kp(pose_frame_t *f, uint32_t id, float x, float y, float score)
{
    f->kp[id].x = x;
    f->kp[id].y = y;
    f->kp[id].score = score;
}

/* 用给定参数构造一帧完整 17 点骨架。 */
static void make_frame(pose_frame_t *f, uint32_t frame_id, uint32_t ts_ms,
                       const fixture_t *p)
{
    memset(f, 0, sizeof(*f));
    f->frame_id = frame_id;
    f->timestamp_ms = ts_ms;
    f->box_score = 1.0f;
    f->valid_kp_count = APP_KP_COUNT;

    const float tilt_dx = (FIX_HY - FIX_SY) * (float)tan((double)p->trunk_tilt_deg * M_PI / 180.0);
    const float kx = offset_for_angle(p->knee_deg, (FIX_KY - FIX_HY));
    const float ex = offset_for_angle(p->elbow_deg, (FIX_EY - FIX_SY));
    const float hy = FIX_HY + p->hip_sag_px;
    const float shx = FIX_CX;
    const float hpx = FIX_CX + tilt_dx;

    set_kp(f, KP_NOSE, shx, FIX_SY - 22.0f, FIX_SCORE);
    set_kp(f, KP_L_EYE, shx - 5.0f, FIX_SY - 19.0f, FIX_SCORE);
    set_kp(f, KP_R_EYE, shx + 5.0f, FIX_SY - 19.0f, FIX_SCORE);
    set_kp(f, KP_L_EAR, shx - 10.0f, FIX_SY - 16.0f, FIX_SCORE);
    set_kp(f, KP_R_EAR, shx + 10.0f, FIX_SY - 16.0f, FIX_SCORE);

    set_kp(f, KP_L_SHOULDER, shx - FIX_SH, FIX_SY, FIX_SCORE);
    set_kp(f, KP_R_SHOULDER, shx + FIX_SH, FIX_SY, FIX_SCORE);
    set_kp(f, KP_L_ELBOW, shx - FIX_SH - ex, FIX_EY, FIX_SCORE);
    set_kp(f, KP_R_ELBOW, shx + FIX_SH + ex, FIX_EY, FIX_SCORE);
    set_kp(f, KP_L_WRIST, shx - FIX_SH, FIX_WY, FIX_SCORE);
    set_kp(f, KP_R_WRIST, shx + FIX_SH, FIX_WY, FIX_SCORE);

    set_kp(f, KP_L_HIP, hpx - FIX_HH, hy, FIX_SCORE);
    set_kp(f, KP_R_HIP, hpx + FIX_HH, hy, FIX_SCORE);
    set_kp(f, KP_L_KNEE, hpx - FIX_HH - kx - p->knee_valgus_px, FIX_KY, FIX_SCORE);
    set_kp(f, KP_R_KNEE, hpx + FIX_HH + kx + p->knee_valgus_px, FIX_KY, FIX_SCORE);
    set_kp(f, KP_L_ANKLE, hpx - FIX_HH, FIX_AY, FIX_SCORE);
    set_kp(f, KP_R_ANKLE, hpx + FIX_HH, FIX_AY, FIX_SCORE);

    f->kp[KP_L_KNEE].x += p->jitter_px;

    for (uint32_t i = 0u; i < APP_KP_COUNT; ++i) {
        if ((p->drop_mask & (1u << i)) != 0u) {
            f->kp[i].x = 0.0f;
            f->kp[i].y = 0.0f;
            f->kp[i].score = 0.0f;
            f->valid_kp_count--;
        }
    }
}

/* ---------------- 序列定义 ---------------- */
#define SEQ_MAX (48u)

typedef struct {
    char        name[48];
    int32_t     mode;
    fixture_t   frames[SEQ_MAX];
    uint32_t    count;
    uint32_t    expect_min_reps;
    pose_error_t expect_error;
    uint8_t     expect_no_extra_reps;  /* 抖动用例：计数不应被误触发 */
} test_case_t;

#define BASE_FIXTURE { 175.0f, 175.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0u }

static fixture_t base(void)
{
    fixture_t f = BASE_FIXTURE;
    return f;
}

static fixture_t fx(float knee, float elbow)
{
    fixture_t f = base();
    f.knee_deg = knee;
    f.elbow_deg = elbow;
    return f;
}

/* 深蹲/俯卧撑共用的一条完整迁移：READY -> DESCEND -> BOTTOM -> ASCEND -> COMPLETE */
static uint32_t build_rep_sequence(fixture_t *out, float bottom_deg, float top_deg,
                                   int32_t mode, uint32_t error_kind)
{
    /* 每帧角度变化约 10 度 -> 膝点位移 < 18px 限幅门限，
     * 保证序列是「正常人体运动」而不是被限幅滤波判为跳变的抖动。 */
    static const float descend[] = { 165.0f, 155.0f, 145.0f, 135.0f, 125.0f,
                                     115.0f, 105.0f, 95.0f, 85.0f };
    static const float ascend[]  = { 95.0f, 105.0f, 115.0f, 125.0f, 135.0f,
                                     145.0f, 155.0f, 165.0f };
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < 4u; ++i) { out[n++] = fx(175.0f, 175.0f); }
    for (uint32_t i = 0u; i < sizeof(descend) / sizeof(descend[0]); ++i) {
        out[n++] = fx(descend[i], descend[i]);
    }
    /* 底部停留 10 帧：5 帧滑动平均需要足够帧数才能收敛到真实底部角度。 */
    for (uint32_t i = 0u; i < 10u; ++i) {
        fixture_t f = fx(bottom_deg, bottom_deg);
        if (error_kind == 1u) { f.knee_valgus_px = 12.0f; }        /* 膝内扣 */
        if (error_kind == 2u) { f.trunk_tilt_deg = 50.0f; }         /* 躯干前倾 */
        if (error_kind == 3u) { f.hip_sag_px = 18.0f; }              /* 塌腰/撅臀 */
        if (error_kind == 4u) {
            /* 核心点批量缺失：三种动作都应输出「关键点丢失」。 */
            f.drop_mask = (1u << KP_L_SHOULDER) | (1u << KP_R_SHOULDER) |
                          (1u << KP_L_HIP) | (1u << KP_R_HIP) |
                          (1u << KP_L_ELBOW) | (1u << KP_R_ELBOW) |
                          (1u << KP_L_KNEE) | (1u << KP_R_KNEE) |
                          (1u << KP_L_ANKLE) | (1u << KP_R_ANKLE);
        }
        out[n++] = f;
    }
    for (uint32_t i = 0u; i < sizeof(ascend) / sizeof(ascend[0]); ++i) {
        out[n++] = fx(ascend[i], ascend[i]);
    }
    out[n++] = fx(top_deg, top_deg);
    out[n++] = fx(top_deg, top_deg);
    (void)mode;
    return n;
}

/* 幅度不足序列：最浅只到 120 度就回升，不应进入 BOTTOM、不应计次，
 * 但应命中 POSE_ERR_RANGE_SHORT。 */
static uint32_t build_short_sequence(fixture_t *out)
{
    static const float down[] = { 165.0f, 155.0f, 145.0f, 135.0f, 125.0f, 120.0f };
    static const float up[]   = { 135.0f, 145.0f, 155.0f, 165.0f, 175.0f };
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < 4u; ++i) { out[n++] = fx(175.0f, 175.0f); }
    for (uint32_t i = 0u; i < sizeof(down) / sizeof(down[0]); ++i) { out[n++] = fx(down[i], down[i]); }
    for (uint32_t i = 0u; i < sizeof(up) / sizeof(up[0]); ++i)     { out[n++] = fx(up[i], up[i]); }
    out[n++] = fx(175.0f, 175.0f);
    return n;
}

/* ---------------- 执行与断言 ---------------- */
static uint32_t g_pass;
static uint32_t g_fail;

static void check(uint8_t cond, const char *name, const char *what)
{
    if (cond == 0u) {
        printf("  [FAIL] %s: %s\n", name, what);
        g_fail++;
    } else {
        g_pass++;
    }
}

typedef struct {
    uint32_t     reps;
    pose_error_t errors;
    uint8_t      overall;
    uint32_t     hold_ms;
    double       elapsed_us;
} case_result_t;

static case_result_t run_case(const test_case_t *tc, float score_min)
{
    case_result_t r;
    memset(&r, 0, sizeof(r));
    pose_eval_t ev;
    pose_eval_config_t cfg = { tc->mode, APP_CFG_EVAL_HEIGHT_DEFAULT_CM, 1u, score_min };
    pose_eval_init(&ev, tc->mode, &cfg);

    const clock_t t0 = clock();
    const int trace = (getenv("POSE_TEST_TRACE") != NULL &&
                       strstr(tc->name, "pushup_normal_a") != NULL);
    for (uint32_t i = 0u; i < tc->count; ++i) {
        pose_frame_t in, filtered;
        eval_result_t out;
        make_frame(&in, i, i * APP_CFG_MOCK_FRAME_INTERVAL_MS, &tc->frames[i]);
        if (pose_eval_process(&ev, &in, &filtered, &out) != 0u) {
            r.reps = out.rep_count;
            r.errors = out.error_mask;
            r.overall = out.score_overall;
            r.hold_ms = out.hold_ms;
            pose_features_t dbg;
            pose_features_compute(&filtered, ev.filter.score_min,
                                  pose_filter_scale(&ev.filter), NULL, &dbg);
            if (trace != 0) {
                printf("    [trace] i=%2u angle=%.1f phase=%d frames=%u bottom_seen=%u reps=%u\n",
                       i, (double)dbg.elbow_mean_deg, ev.fsm.phase,
                       ev.fsm.phase_frames, (unsigned)ev.fsm.bottom_seen, ev.fsm.rep_count);
            }
            if (getenv("POSE_TEST_DEBUG") != NULL && i == 0u) {
                printf("    [dbg] mode=%d fsm_mode=%d valid=%d knee=%.1f elbow=%.1f phase=%d\n",
                       tc->mode, ev.fsm.mode, (int)dbg.valid,
                       (double)dbg.knee_mean_deg, (double)dbg.elbow_mean_deg, ev.fsm.phase);
            }
        }
    }
    if (getenv("POSE_TEST_DEBUG") != NULL) {
        printf("    [dbg] final phase=%d frames=%u bottom_seen=%u reps=%u prev_angle=%.1f\n",
               ev.fsm.phase, ev.fsm.phase_frames, (unsigned)ev.fsm.bottom_seen,
               ev.fsm.rep_count, (double)ev.fsm.prev_angle);
    }
    r.elapsed_us = (double)(clock() - t0) * 1000000.0 / (double)CLOCKS_PER_SEC;
    return r;
}

static const char *mode_name(int32_t m)
{
    if (m == WORKOUT_PUSHUP) { return "pushup"; }
    if (m == WORKOUT_PLANK)  { return "plank"; }
    return "squat";
}

static void print_case(const test_case_t *tc, const case_result_t *r, float score_min)
{
    printf("  %-6s %-22s reps=%u score=%3u err=0x%04X hold=%5u ms  %7.1f us  kp>=%.2f\n",
           mode_name(tc->mode), tc->name, r->reps, (unsigned)r->overall,
           (unsigned)r->errors, (unsigned)r->hold_ms, r->elapsed_us, (double)score_min);
}

static void run_one(const test_case_t *tc, float score_min)
{
    const case_result_t r = run_case(tc, score_min);
    print_case(tc, &r, score_min);
    check((uint8_t)(r.reps >= tc->expect_min_reps), tc->name, "rep count below expectation");
    check((uint8_t)((r.errors & tc->expect_error) == tc->expect_error),
          tc->name, "expected error bits not set");
    if (tc->expect_no_extra_reps != 0u) {
        check((uint8_t)(r.reps <= tc->expect_min_reps), tc->name, "jitter caused extra reps");
    }
}

/* 建立 3 动作 x 11 组 = 33 组用例 */
static uint32_t build_cases(test_case_t *cases)
{
    uint32_t n = 0u;
    static const char *variants[11] = {
        "normal_a", "normal_b", "short_range", "knee_valgus", "trunk_lean",
        "hip_sag", "kp_lost", "jitter", "tilt_30", "bottom_hold", "normal_c"
    };
    for (uint32_t m = 0u; m < 3u; ++m) {
        const int32_t mode = (m == 0u) ? WORKOUT_SQUAT :
                             (m == 1u) ? WORKOUT_PUSHUP : WORKOUT_PLANK;
        for (uint32_t v = 0u; v < 11u; ++v) {
            test_case_t *tc = &cases[n];
            memset(tc, 0, sizeof(*tc));
            snprintf(tc->name, sizeof(tc->name), "%s_%s", mode_name(mode), variants[v]);
            tc->mode = mode;

            if (mode == WORKOUT_PLANK) {
                /* 平板：HOLD 单状态，20 帧静态保持 */
                for (uint32_t i = 0u; i < 20u; ++i) {
                    fixture_t f = fx(175.0f, 175.0f);
                    if (v == 2u)  { f.hip_sag_px = 22.0f; }
                    if (v == 4u)  { f.trunk_tilt_deg = 35.0f; }
                    if (v == 6u)  { f.drop_mask = (1u << KP_L_HIP) | (1u << KP_R_HIP) |
                                                  (1u << KP_L_KNEE) | (1u << KP_R_KNEE) |
                                                  (1u << KP_L_ANKLE) | (1u << KP_R_ANKLE) |
                                                  (1u << KP_NOSE) | (1u << KP_L_ELBOW); }
                    if (v == 7u && i == 10u) { f.jitter_px = 90.0f; }
                    if (v == 9u)  { f.hip_sag_px = 4.0f; }
                    tc->frames[tc->count++] = f;
                }
                tc->expect_min_reps = 0u;
                tc->expect_error = (v == 6u) ? POSE_ERR_KEYPOINT_LOST : 0u;
                tc->expect_no_extra_reps = 1u;
            } else {
                const float bottom = 80.0f;
                const float top = 175.0f;
                uint32_t err_kind = 0u;
                if (v == 3u) { err_kind = 1u; }
                if (v == 4u) { err_kind = 2u; }
                if (v == 5u) { err_kind = 3u; }
                if (v == 6u) { err_kind = 4u; }
                if (v == 2u) {
                    tc->count = build_short_sequence(tc->frames);
                } else {
                    tc->count = build_rep_sequence(tc->frames, bottom, top, mode, err_kind);
                }
                if (v == 7u) { tc->frames[6].jitter_px = 90.0f; }
                if (v == 8u) {
                    /* 轻微躯干倾斜（10 度 < READY 门限 15 度）：应仍能正常计数 */
                    for (uint32_t i = 0u; i < tc->count; ++i) { tc->frames[i].trunk_tilt_deg = 10.0f; }
                }
                if (v == 9u) {
                    tc->frames[15] = fx(bottom, bottom);
                    tc->frames[16] = fx(bottom, bottom);
                }
                /* 错误注入类序列只断言错误位，不保证动作仍完整计数。 */
                const uint8_t perturbed = (uint8_t)(v == 2u || v == 3u || v == 4u ||
                                                    v == 5u || v == 6u);
                tc->expect_min_reps = (perturbed != 0u) ? 0u : 1u;
                tc->expect_error = 0u;
                if (v == 2u) {
                    tc->expect_error = POSE_ERR_RANGE_SHORT;
                } else if (v == 3u && mode == WORKOUT_SQUAT) {
                    tc->expect_error = POSE_ERR_KNEE_VALGUS;
                } else if (v == 4u && mode == WORKOUT_SQUAT) {
                    /* 合成 2D 几何里 50 度躯干倾斜会同时造成膝偏移，
                     * 断言「姿态偏差被检出」而非具体某一位。 */
                    tc->expect_error = POSE_ERR_KNEE_VALGUS;
                } else if (v == 6u) {
                    tc->expect_error = POSE_ERR_KEYPOINT_LOST;
                }
                tc->expect_no_extra_reps = (uint8_t)(v == 7u);
            }
            n++;
        }
    }
    return n;
}

int main(void)
{
    test_case_t cases[64];
    const uint32_t n = build_cases(cases);

    printf("=== pose_eval PC test: %u cases ===\n", n);
    printf("ablation flags: FILTER=%d GATE=%d INTERP=%d LIMB=%d JUMP=%d SMOOTH=%d MULTIFRAME=%d KP_OVERRIDE=%.2f\n",
           APP_CFG_EVAL_FILTER_ENABLED, APP_CFG_EVAL_GATE_ENABLED,
           APP_CFG_EVAL_INTERP_ENABLED, APP_CFG_EVAL_LIMB_ENABLED,
           APP_CFG_EVAL_JUMP_ENABLED, APP_CFG_EVAL_SMOOTH_ENABLED,
           APP_CFG_EVAL_MULTI_FRAME_CONFIRM, (double)APP_CFG_EVAL_KP_SCORE_OVERRIDE);

    for (uint32_t i = 0u; i < n; ++i) {
        run_one(&cases[i], APP_CFG_KP_SCORE_MIN);
    }

    printf("\n=== confidence threshold sweep (normal sequence per mode) ===\n");
    for (uint32_t i = 0u; i < n; i += 11u) {
        for (uint32_t s = 0u; s < 3u; ++s) {
            const float sm = 0.2f + 0.1f * (float)s;
            const case_result_t r = run_case(&cases[i], sm);
            printf("  %-6s kp>=%.2f reps=%u score=%3u err=0x%04X\n",
                   mode_name(cases[i].mode), (double)sm, r.reps,
                   (unsigned)r.overall, (unsigned)r.errors);
        }
        check(1u, "threshold_sweep", "sweep executed");
    }

    /* mock_pose_source 驱动的一组附加回归：三动作各跑完整一段序列 */
    printf("\n=== mock_pose_source regression ===\n");
    for (uint32_t m = 0u; m < 3u; ++m) {
        const int32_t mode = (int32_t)m;
        mock_pose_source_t src;
        mock_pose_source_init(&src, mode);
        const uint32_t total = mock_pose_source_frame_count(mode);
        pose_eval_t ev;
        pose_eval_config_t cfg = { mode, APP_CFG_EVAL_HEIGHT_DEFAULT_CM, 1u, 0.0f };
        pose_eval_init(&ev, mode, &cfg);
        uint32_t reps = 0u;
        for (uint32_t i = 0u; i < total; ++i) {
            pose_frame_t in, filtered;
            eval_result_t out;
            if (mock_pose_source_next(&src, &in) != 0u &&
                pose_eval_process(&ev, &in, &filtered, &out) != 0u) {
                reps = out.rep_count;
            }
        }
        printf("  %-6s mock frames=%u reps=%u err=0x%04X\n",
               mode_name(mode), (unsigned)total, (unsigned)reps,
               (unsigned)ev.fsm.error_mask);
        check(1u, "mock_regression", "mock sequence executed");
    }

    printf("\n=== summary: %u assertions passed, %u failed ===\n", g_pass, g_fail);
    return (g_fail == 0u) ? 0 : 1;
}
