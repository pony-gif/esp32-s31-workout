/*
 * pose_features.h —— 几何特征层（任务 C，纯 C）
 *
 * 只依赖标准 C、<math.h> 与契约头 app_types.h / app_config.h，
 * 不含任何 ESP-IDF / FreeRTOS / LVGL / BSP 头，可在 PC 上单独编译。
 *
 * 约定：COCO 17 点顺序见 app_types.h；(0,0) 或 score 低于门限视为无效点。
 * 任一参与计算的关键点无效时，相关特征不写 0 顶替，而是把对应 side 标为不可用；
 * 核心躯干点缺失时整条特征 valid=0，由下游输出「关键点丢失」。
 */
#ifndef POSE_FEATURES_H
#define POSE_FEATURES_H

#include <stdint.h>
#include "app_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PF_SIDE_L (0u)
#define PF_SIDE_R (1u)

/* ---- 基础几何（供 filter / fsm 复用） ---- */
float pf_dist(float ax, float ay, float bx, float by);
/* B 为顶点：theta = arccos(BA·BC / (|BA||BC|))，单位度；退化时返回 180。 */
float pf_angle_deg(float ax, float ay, float bx, float by, float cx, float cy);
/* 点 P 到直线 AB 的距离。 */
float pf_point_line_dist(float px, float py, float ax, float ay, float bx, float by);
/* 单个关键点是否有效：score 达门限且坐标不是官方约定的 (0,0)。 */
uint8_t pf_kp_ok(const pose_frame_t *f, uint32_t id, float score_min);

typedef struct {
    uint8_t valid;              /* 核心躯干点齐全 */
    uint8_t side_ok[2];         /* 左右侧肢段是否可参与角度计算 */
    float   torso_len_px;       /* 肩中点到髋中点距离，像素 */
    float   knee_deg[2];        /* 左/右膝角，度 */
    float   elbow_deg[2];       /* 左/右肘角，度 */
    float   knee_mean_deg;
    float   knee_diff_deg;
    float   elbow_mean_deg;
    float   elbow_diff_deg;
    float   trunk_tilt_deg;     /* 肩中点—髋中点与竖直方向夹角 */
    float   collinear_dev_deg;  /* 肩中点—髋中点—膝/踝中点近共线偏差 */
    float   hip_norm_y;         /* 髋中点高度 / 躯干长 */
    float   knee_valgus_ratio;  /* 膝相对髋踝连线偏移 / 髋宽 */
    float   arm_abduction_deg;  /* 肩肘连线与躯干夹角（取可用侧较大者） */
    float   rom_norm;           /* 动作幅度，0~1 */
    float   disp_norm;          /* 髋中点帧间位移 / 躯干长 */
    float   nose_offset_norm;   /* nose 相对肩中点偏移 / 躯干长（低头判据） */
    float   hip_line_offset_norm; /* 髋点相对肩—踝连线偏移 / 躯干长（塌腰/撅臀） */
    int8_t  hip_side;            /* +1 髋在肩踝连线下方（塌腰），-1 上方（撅臀），0 无 */
} pose_features_t;

/*
 * 计算一帧几何特征。
 *   f             输入帧（通常已过 pose_filter）
 *   score_min     关键点置信度门限（消融实验可传 0.2/0.3/0.4）
 *   scale_px_per_cm 尺度标定得到的像素/厘米；所有长度量按它或躯干长归一化
 *   prev          上一帧（可为 NULL，用于相对位移）
 * 返回 out->valid；即使 valid=0，out 其余字段也已清零，调用方可安全读取。
 */
uint8_t pose_features_compute(const pose_frame_t *f, float score_min,
                              float scale_px_per_cm, const pose_frame_t *prev,
                              pose_features_t *out);

#ifdef __cplusplus
}
#endif

#endif /* POSE_FEATURES_H */
