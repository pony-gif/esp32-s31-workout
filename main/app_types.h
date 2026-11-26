/*
 * app_types.h —— 姿态训练终端「公共数据类型契约」
 *
 * 本文件只定义数据结构，不含任何业务逻辑，也不包含任何函数实现。
 *
 * 硬性约束（见 app_contract.md）：
 *   1. 纯 C：只 include <stdint.h>，不 include 任何 ESP-IDF / LVGL / BSP /
 *      FreeRTOS 头文件，以便姿态评估模块将来能在 PC 上用
 *      gcc -std=c11 -Wall -Wextra 单独编译并做单元测试。
 *   2. 所有结构体字段一律使用固定宽度类型（uint8_t / uint16_t / uint32_t /
 *      int32_t / float），显式补齐填充字节，避免跨任务、跨编译器对齐差异。
 *   3. 每个字段都注明「由哪个任务写 / 由哪个任务读」，事件总线拓扑见
 *      app_events.h。
 *
 * 本契约一旦确定，后续各段不得擅自改动字段名；确需扩展须先说明兼容方案。
 */
#ifndef APP_TYPES_H
#define APP_TYPES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* COCO 17 关键点数量。数组中该维度只允许使用本宏，不得散落字面量。 */
#define APP_KP_COUNT (17u)

/*
 * COCO 17 关键点枚举，顺序固定，与官方 Python 参考
 * yolo11n_pose.py 的关键点输出顺序一一对应。
 *
 * 官方 SKELETON 连接与枚举的对应关系（顺序、含义完全一致）：
 *   (5,7)  L_shoulder-L_elbow      (7,9)   L_elbow-L_wrist
 *   (6,8)  R_shoulder-R_elbow      (8,10)  R_elbow-R_wrist
 *   (5,6)  L_shoulder-R_shoulder   (5,11)  L_shoulder-L_hip
 *   (6,12) R_shoulder-R_hip        (11,12) L_hip-R_hip
 *   (11,13)L_hip-L_knee            (13,15) L_knee-L_ankle
 *   (12,14)R_hip-R_knee            (14,16) R_knee-R_ankle
 *
 * 官方约定：坐标 (0,0) 表示该关键点无效；本工程统一用 score 低于
 * APP_CFG_KP_SCORE_MIN 表示无效，且把无效点坐标显式写成 (0,0)。
 */
typedef enum {
    KP_NOSE       = 0,
    KP_L_EYE      = 1,
    KP_R_EYE      = 2,
    KP_L_EAR      = 3,
    KP_R_EAR      = 4,
    KP_L_SHOULDER = 5,
    KP_R_SHOULDER = 6,
    KP_L_ELBOW    = 7,
    KP_R_ELBOW    = 8,
    KP_L_WRIST    = 9,
    KP_R_WRIST    = 10,
    KP_L_HIP      = 11,
    KP_R_HIP      = 12,
    KP_L_KNEE     = 13,
    KP_R_KNEE     = 14,
    KP_L_ANKLE    = 15,
    KP_R_ANKLE    = 16
} kp_id_t;

/* 单个关键点。x/y 为摄像头 QVGA 320x240 像素坐标，原点左上，
 * score 为模型输出的置信度（0.0~1.0）。 */
typedef struct {
    float x;
    float y;
    float score;
} kp_t;

/*
 * 一帧姿态数据。capture_task 产生帧号与时间戳，inference_task 填写
 * 关键点、检测框分数与耗时分段；evaluator_task 只读。
 * 帧缓冲由 capture_task 复用（见 app_contract.md），本结构体不拥有图像内存。
 */
typedef struct {
    uint32_t frame_id;         /* 写: capture_task      读: 全链路 */
    uint32_t timestamp_ms;     /* 写: capture_task      读: ui_task / evaluator_task */
    uint32_t preprocess_us;    /* 写: inference_task    读: 性能监控 */
    uint32_t infer_us;         /* 写: inference_task    读: 性能监控 */
    uint32_t postprocess_us;   /* 写: inference_task    读: 性能监控 */
    float    box_score;        /* 写: inference_task    读: evaluator_task */
    kp_t     kp[APP_KP_COUNT]; /* 写: inference_task    读: evaluator_task / ui_task */
    uint8_t  valid_kp_count;   /* 写: inference_task    读: evaluator_task */
    uint8_t  reserved[3];      /* 显式填充，保持 4 字节对齐 */
} pose_frame_t;

/* 训练动作。IDLE 表示未开始/已结束，不参与评估。 */
typedef enum {
    WORKOUT_SQUAT  = 0,
    WORKOUT_PUSHUP = 1,
    WORKOUT_PLANK  = 2,
    WORKOUT_IDLE   = 3
} workout_mode_t;

/*
 * 动作阶段。深蹲/俯卧撑共用 DESCEND_OR_FLEX → BOTTOM → ASCEND_OR_EXTEND；
 * 平板支撑使用 HOLD；COMPLETE 表示一次计数完成。
 */
typedef enum {
    POSE_PHASE_READY            = 0,
    POSE_PHASE_DESCEND_OR_FLEX  = 1,
    POSE_PHASE_BOTTOM           = 2,
    POSE_PHASE_ASCEND_OR_EXTEND = 3,
    POSE_PHASE_COMPLETE         = 4,
    POSE_PHASE_HOLD             = 5
} pose_phase_t;

/* 分项评分标识，用于「最低分项」字段。 */
typedef enum {
    SCORE_ITEM_RANGE     = 0,  /* 幅度 */
    SCORE_ITEM_ALIGNMENT = 1,  /* 对线 */
    SCORE_ITEM_STABILITY = 2   /* 稳定 */
} score_item_t;

/*
 * 错误码位掩码（uint32_t，可组合）。由 evaluator_task 写，
 * ui_task 显示、voice_task 播报。
 */
typedef uint32_t pose_error_t;
enum {
    POSE_ERR_KNEE_VALGUS       = (1u << 0),  /* 膝内扣 */
    POSE_ERR_RANGE_SHORT       = (1u << 1),  /* 幅度不足 */
    POSE_ERR_TRUNK_LEAN        = (1u << 2),  /* 躯干过度前倾 */
    POSE_ERR_ASYMMETRY         = (1u << 3),  /* 左右不对称 */
    POSE_ERR_SAG               = (1u << 4),  /* 塌腰 */
    POSE_ERR_HIP_RAISE         = (1u << 5),  /* 撅臀 */
    POSE_ERR_ARM_ABDUCTION     = (1u << 6),  /* 手臂外展过大 */
    POSE_ERR_KEYPOINT_LOST     = (1u << 7),  /* 关键点丢失 */
    POSE_ERR_CAMERA_OFFSET     = (1u << 8)   /* 机位偏移 */
};

/* 一次评估结果。全部由 evaluator_task 写，ui_task / voice_task 只读。 */
typedef struct {
    int32_t      mode;             /* workout_mode_t */
    int32_t      phase;            /* pose_phase_t */
    uint32_t     rep_count;        /* 累计次数 */
    uint32_t     hold_ms;          /* 平板支撑保持时长，单位 ms */
    float        pass_ratio;       /* 合格帧 / 总帧，0.0~1.0 */
    pose_error_t error_mask;       /* 历史累计错误（评分/统计用） */
    pose_error_t warn_mask;        /* 当前确认需提示的错误（UI 单条提示用） */
    uint8_t      score_range;      /* 幅度分 0~100 */
    uint8_t      score_alignment;  /* 对线分 0~100 */
    uint8_t      score_stability;  /* 稳定分 0~100 */
    uint8_t      score_overall;    /* 综合分 0~100 */
    uint8_t      weakest_item;     /* score_item_t，最低分项 */
    uint8_t      counted;          /* 本次是否已完成一次计数：0/1 */
    uint8_t      low_confidence;   /* 置信度不足标记：0/1 */
    /* ---- 按 rep 结算的分数：训练页显示「最近一次动作」的质量 ---- */
    uint8_t      last_score_overall;   /* 最近一次 rep 综合分（无 rep 时为 100） */
    uint8_t      last_score_range;     /* 最近一次 rep 幅度分 */
    uint8_t      last_score_alignment; /* 最近一次 rep 对线分 */
    uint8_t      last_score_stability; /* 最近一次 rep 稳定分 */
    uint8_t      scored_reps;          /* 已结算 rep 数；0 表示还没做过完整动作 */
    uint8_t      reserved8[1];     /* 显式填充，把下面的 uint32 对齐到 4 字节 */
    uint32_t     rep_ms;           /* 本次 rep 用时（下放+上起），ms；无 rep 时为 0 */
    uint32_t     bottom_ms;        /* 本次 BOTTOM 停留时长，ms */
    /* ---- 关键关节角度（训练页按当前动作显示，0 表示该角度不可用）----
     * 深蹲  : main=平均膝角  left=左膝  right=右膝   aux=躯干倾角
     * 俯卧撑: main=平均肘角  left=左肘  right=右肘   aux=躯干共线偏差
     * 平板  : main=共线偏差  left=髋偏移x100          aux=躯干倾角 */
    float        ang_main_deg;
    float        ang_left_deg;
    float        ang_right_deg;
    float        ang_aux_deg;
} eval_result_t;

/* 语音指令。由语音识别模块写，经事件总线投递到 evaluator_task。 */
typedef enum {
    VOICE_CMD_START        = 0,
    VOICE_CMD_PAUSE        = 1,
    VOICE_CMD_END          = 2,
    VOICE_CMD_SWITCH_MODE  = 3,
    VOICE_CMD_REPEAT_DEMO  = 4,
    VOICE_CMD_SHOW_RESULT  = 5
} voice_cmd_t;

/*
 * 系统事件枚举。EVT_CMD_* 与 voice_cmd_t 一一对应，
 * 保证「语音指令 → 事件」映射不需要额外的魔法数字。
 */
typedef enum {
    EVT_FRAME_READY      = 0,
    EVT_REP_COUNTED      = 1,
    EVT_ERROR_DETECTED   = 2,
    EVT_POSTURE_WARN     = 3,
    EVT_SET_COMPLETE     = 4,
    EVT_MODE_CHANGED     = 5,
    EVT_CMD_START        = 6,
    EVT_CMD_PAUSE        = 7,
    EVT_CMD_END          = 8,
    EVT_CMD_SWITCH_MODE  = 9,
    EVT_CMD_REPEAT_DEMO  = 10,
    EVT_CMD_SHOW_RESULT  = 11,
    EVT_SYS_LOW_MEM      = 12,
    EVT_SYS_ERROR        = 13,
    /* UI 扩展：训练页「开始」按钮 -> 3 秒倒计时后再开始训练。加在末尾，
     * 不改变已有事件取值（契约层与语音映射不受影响）。 */
    EVT_CMD_START_COUNTDOWN = 14,
    /* 选择页身高调节（ADC 按键长按 VOL±）。value 携带 ±cm 步长：
     * 放在事件里而不是让按键任务直接调 lv_*，保证只有 ui_task 碰控件。 */
    EVT_CMD_ADJUST_HEIGHT   = 15
} sys_event_t;

/* 固定宽度与对齐的编译期自检：C11 _Static_assert，PC 与 IDF 均可用。 */
_Static_assert(sizeof(float)    == 4u, "float must be 32-bit IEEE754");
_Static_assert(sizeof(uint32_t) == 4u, "uint32_t must be 4 bytes");
_Static_assert(sizeof(kp_t)     == 12u, "kp_t must be 3 x float without padding");
_Static_assert(sizeof(pose_frame_t) % 4u == 0u, "pose_frame_t must be 4-byte aligned");
_Static_assert(sizeof(eval_result_t) % 4u == 0u, "eval_result_t must be 4-byte aligned");

#ifdef __cplusplus
}
#endif

#endif /* APP_TYPES_H */
