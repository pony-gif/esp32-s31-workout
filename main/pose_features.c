/*
 * pose_features.c —— 几何特征实现（任务 C，纯 C）
 * 角度一律用度数；长度一律按躯干长或标定尺度归一化；
 * 无效关键点不参与计算、不用 0 顶替。
 */
#include "pose_features.h"

#include <math.h>
#include <string.h>
#include "app_config.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define PF_RAD_TO_DEG (180.0f / (float)M_PI)
#define PF_EPS        (1e-4f)
#define PF_FULL_ANGLE (180.0f)

float pf_dist(float ax, float ay, float bx, float by)
{
    const float dx = bx - ax;
    const float dy = by - ay;
    return sqrt(dx * dx + dy * dy);
}

float pf_angle_deg(float ax, float ay, float bx, float by, float cx, float cy)
{
    const float bax = ax - bx;
    const float bay = ay - by;
    const float bcx = cx - bx;
    const float bcy = cy - by;
    const float na = sqrt(bax * bax + bay * bay);
    const float nc = sqrt(bcx * bcx + bcy * bcy);
    if (na < PF_EPS || nc < PF_EPS) {
        return PF_FULL_ANGLE;
    }
    float c = (bax * bcx + bay * bcy) / (na * nc);
    if (c > 1.0f)  { c = 1.0f; }
    if (c < -1.0f) { c = -1.0f; }
    return acos(c) * PF_RAD_TO_DEG;
}

float pf_point_line_dist(float px, float py, float ax, float ay, float bx, float by)
{
    const float abx = bx - ax;
    const float aby = by - ay;
    const float len = sqrt(abx * abx + aby * aby);
    if (len < PF_EPS) {
        return pf_dist(px, py, ax, ay);
    }
    const float cross = (abx * (py - ay) - aby * (px - ax));
    return fabs(cross) / len;
}

uint8_t pf_kp_ok(const pose_frame_t *f, uint32_t id, float score_min)
{
    if (f == NULL || id >= APP_KP_COUNT) {
        return 0u;
    }
    const kp_t *p = &f->kp[id];
    if (p->score < score_min) {
        return 0u;
    }
    /* 官方约定 (0,0) 为无效点 */
    if (fabs(p->x) < PF_EPS && fabs(p->y) < PF_EPS) {
        return 0u;
    }
    return 1u;
}

static void pf_midpoint(const pose_frame_t *f, uint32_t a, uint32_t b,
                        float *x, float *y)
{
    *x = (f->kp[a].x + f->kp[b].x) * 0.5f;
    *y = (f->kp[a].y + f->kp[b].y) * 0.5f;
}

uint8_t pose_features_compute(const pose_frame_t *f, float score_min,
                              float scale_px_per_cm, const pose_frame_t *prev,
                              pose_features_t *out)
{
    if (f == NULL || out == NULL) {
        return 0u;
    }
    memset(out, 0, sizeof(*out));
    /* 标定尺度只用于把像素长度换算成厘米量级；角度与归一化比值不依赖它。 */
    (void)scale_px_per_cm;

    /* 核心躯干点：双肩 + 双髋。缺一即整帧无效，不允许用 0 顶替。 */
    const uint32_t core[4] = { KP_L_SHOULDER, KP_R_SHOULDER, KP_L_HIP, KP_R_HIP };
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (pf_kp_ok(f, core[i], score_min) == 0u) {
            return 0u;
        }
    }

    float sh_x, sh_y, hip_x, hip_y;
    pf_midpoint(f, KP_L_SHOULDER, KP_R_SHOULDER, &sh_x, &sh_y);
    pf_midpoint(f, KP_L_HIP, KP_R_HIP, &hip_x, &hip_y);
    const float torso = pf_dist(sh_x, sh_y, hip_x, hip_y);
    if (torso < PF_EPS) {
        return 0u;
    }
    out->torso_len_px = torso;

    /* 躯干倾斜度：肩中点—髋中点 与竖直方向夹角。竖直方向取 (0,1)。 */
    const float tdx = hip_x - sh_x;
    const float tdy = hip_y - sh_y;
    out->trunk_tilt_deg = atan2(fabs(tdx), fabs(tdy)) * PF_RAD_TO_DEG;

    /* 膝/肘角：左右分别计算，缺失侧只标 side_ok=0，不写 0 度。 */
    const uint32_t knee_triplet[2][3] = {
        { KP_L_HIP, KP_L_KNEE, KP_L_ANKLE },
        { KP_R_HIP, KP_R_KNEE, KP_R_ANKLE }
    };
    const uint32_t elbow_triplet[2][3] = {
        { KP_L_SHOULDER, KP_L_ELBOW, KP_L_WRIST },
        { KP_R_SHOULDER, KP_R_ELBOW, KP_R_WRIST }
    };
    for (uint32_t s = 0u; s < 2u; ++s) {
        const uint32_t *kt = knee_triplet[s];
        if (pf_kp_ok(f, kt[0], score_min) && pf_kp_ok(f, kt[1], score_min) &&
            pf_kp_ok(f, kt[2], score_min)) {
            out->knee_deg[s] = pf_angle_deg(f->kp[kt[0]].x, f->kp[kt[0]].y,
                                            f->kp[kt[1]].x, f->kp[kt[1]].y,
                                            f->kp[kt[2]].x, f->kp[kt[2]].y);
        }
        const uint32_t *et = elbow_triplet[s];
        if (pf_kp_ok(f, et[0], score_min) && pf_kp_ok(f, et[1], score_min) &&
            pf_kp_ok(f, et[2], score_min)) {
            out->elbow_deg[s] = pf_angle_deg(f->kp[et[0]].x, f->kp[et[0]].y,
                                             f->kp[et[1]].x, f->kp[et[1]].y,
                                             f->kp[et[2]].x, f->kp[et[2]].y);
        }
        out->side_ok[s] = (uint8_t)(out->knee_deg[s] > 0.0f || out->elbow_deg[s] > 0.0f);
    }

    if (out->knee_deg[PF_SIDE_L] > 0.0f && out->knee_deg[PF_SIDE_R] > 0.0f) {
        out->knee_mean_deg = (out->knee_deg[0] + out->knee_deg[1]) * 0.5f;
        out->knee_diff_deg = fabs(out->knee_deg[0] - out->knee_deg[1]);
    } else if (out->knee_deg[PF_SIDE_L] > 0.0f) {
        out->knee_mean_deg = out->knee_deg[PF_SIDE_L];
    } else if (out->knee_deg[PF_SIDE_R] > 0.0f) {
        out->knee_mean_deg = out->knee_deg[PF_SIDE_R];
    }
    if (out->elbow_deg[PF_SIDE_L] > 0.0f && out->elbow_deg[PF_SIDE_R] > 0.0f) {
        out->elbow_mean_deg = (out->elbow_deg[0] + out->elbow_deg[1]) * 0.5f;
        out->elbow_diff_deg = fabs(out->elbow_deg[0] - out->elbow_deg[1]);
    } else if (out->elbow_deg[PF_SIDE_L] > 0.0f) {
        out->elbow_mean_deg = out->elbow_deg[PF_SIDE_L];
    } else if (out->elbow_deg[PF_SIDE_R] > 0.0f) {
        out->elbow_mean_deg = out->elbow_deg[PF_SIDE_R];
    }

    /* 躯干共线偏差：肩中点—髋中点—膝/踝中点应接近 180 度。 */
    float low_x = 0.0f, low_y = 0.0f;
    uint8_t has_low = 0u;
    if (pf_kp_ok(f, KP_L_ANKLE, score_min) && pf_kp_ok(f, KP_R_ANKLE, score_min)) {
        pf_midpoint(f, KP_L_ANKLE, KP_R_ANKLE, &low_x, &low_y);
        has_low = 1u;
    } else if (pf_kp_ok(f, KP_L_KNEE, score_min) && pf_kp_ok(f, KP_R_KNEE, score_min)) {
        pf_midpoint(f, KP_L_KNEE, KP_R_KNEE, &low_x, &low_y);
        has_low = 1u;
    }
    if (has_low != 0u) {
        const float a = pf_angle_deg(sh_x, sh_y, hip_x, hip_y, low_x, low_y);
        out->collinear_dev_deg = fabs(PF_FULL_ANGLE - a);
        out->hip_line_offset_norm = pf_point_line_dist(hip_x, hip_y, sh_x, sh_y,
                                                       low_x, low_y) / torso;
        /* 有符号叉积：>0 表示髋点落在肩—踝连线下方（塌腰），<0 为撅臀。 */
        const float abx2 = low_x - sh_x;
        const float aby2 = low_y - sh_y;
        const float cross = abx2 * (hip_y - sh_y) - aby2 * (hip_x - sh_x);
        out->hip_side = (cross > 0.0f) ? (int8_t)1 : (cross < 0.0f) ? (int8_t)-1 : (int8_t)0;
    }

    out->hip_norm_y = hip_y / torso;

    /* 膝内扣：膝相对同侧髋—踝连线的横向偏移 / 髋宽。 */
    const float hip_w = pf_dist(f->kp[KP_L_HIP].x, f->kp[KP_L_HIP].y,
                                f->kp[KP_R_HIP].x, f->kp[KP_R_HIP].y);
    if (hip_w > PF_EPS) {
        float worst = 0.0f;
        for (uint32_t s = 0u; s < 2u; ++s) {
            const uint32_t h = (s == PF_SIDE_L) ? KP_L_HIP : KP_R_HIP;
            const uint32_t k = (s == PF_SIDE_L) ? KP_L_KNEE : KP_R_KNEE;
            const uint32_t a = (s == PF_SIDE_L) ? KP_L_ANKLE : KP_R_ANKLE;
            if (pf_kp_ok(f, k, score_min) && pf_kp_ok(f, a, score_min)) {
                const float d = pf_point_line_dist(f->kp[k].x, f->kp[k].y,
                                                   f->kp[h].x, f->kp[h].y,
                                                   f->kp[a].x, f->kp[a].y) / hip_w;
                if (d > worst) { worst = d; }
            }
        }
        out->knee_valgus_ratio = worst;
    }

    /* 手臂外展：肩—肘连线与躯干（肩中点→髋中点）夹角，取可用侧较大者。 */
    for (uint32_t s = 0u; s < 2u; ++s) {
        const uint32_t sh = (s == PF_SIDE_L) ? KP_L_SHOULDER : KP_R_SHOULDER;
        const uint32_t el = (s == PF_SIDE_L) ? KP_L_ELBOW : KP_R_ELBOW;
        if (pf_kp_ok(f, el, score_min)) {
            const float ex = f->kp[el].x - f->kp[sh].x;
            const float ey = f->kp[el].y - f->kp[sh].y;
            const float tx = hip_x - sh_x;
            const float ty = hip_y - sh_y;
            const float ne = sqrt(ex * ex + ey * ey);
            const float nt = sqrt(tx * tx + ty * ty);
            if (ne > PF_EPS && nt > PF_EPS) {
                float c = (ex * tx + ey * ty) / (ne * nt);
                if (c > 1.0f) { c = 1.0f; }
                if (c < -1.0f) { c = -1.0f; }
                const float deg = acos(c) * PF_RAD_TO_DEG;
                if (deg > out->arm_abduction_deg) { out->arm_abduction_deg = deg; }
            }
        }
    }

    /* 动作幅度：膝/肘角相对完全伸展的变化，归一化到 0~1。 */
    const float bend = (out->knee_mean_deg > 0.0f) ? out->knee_mean_deg : out->elbow_mean_deg;
    if (bend > 0.0f) {
        out->rom_norm = (PF_FULL_ANGLE - bend) / PF_FULL_ANGLE;
        if (out->rom_norm < 0.0f) { out->rom_norm = 0.0f; }
        if (out->rom_norm > 1.0f) { out->rom_norm = 1.0f; }
    }

    /* 相对位移：髋中点帧间位移 / 躯干长。 */
    if (prev != NULL) {
        float p_sh_x, p_sh_y, p_hip_x, p_hip_y;
        uint8_t p_ok = 1u;
        for (uint32_t i = 0u; i < 4u; ++i) {
            if (pf_kp_ok(prev, core[i], score_min) == 0u) { p_ok = 0u; }
        }
        if (p_ok != 0u) {
            pf_midpoint(prev, KP_L_SHOULDER, KP_R_SHOULDER, &p_sh_x, &p_sh_y);
            pf_midpoint(prev, KP_L_HIP, KP_R_HIP, &p_hip_x, &p_hip_y);
            const float p_torso = pf_dist(p_sh_x, p_sh_y, p_hip_x, p_hip_y);
            if (p_torso > PF_EPS) {
                out->disp_norm = pf_dist(p_hip_x, p_hip_y, hip_x, hip_y) / p_torso;
            }
        }
    }

    /* 低头：nose 相对肩中点偏移 / 躯干长。 */
    if (pf_kp_ok(f, KP_NOSE, score_min)) {
        out->nose_offset_norm = pf_dist(f->kp[KP_NOSE].x, f->kp[KP_NOSE].y,
                                        sh_x, sh_y) / torso;
    }

    out->valid = 1u;
    return 1u;
}
