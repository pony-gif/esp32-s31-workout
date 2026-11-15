/*
 * app_config.h —— 全局阈值与常量的唯一出处
 *
 * 硬性约束：本工程所有业务阈值、门限、帧数、几何尺寸、队列参数一律在
 * 此文件定义；其它文件不得散落魔法数字（0/1、数组下标、循环增量等
 * 语言级字面量除外）。每条常量必须标注单位与来源：
 *   [开题报告原文] —— 需求文档明确给定
 *   [官方示例]     —— 官方 yolo11n_pose.py / ESP-DL 参考值
 *   [初值待标定]   —— 工程初值，实机标定后只改本文件
 *
 * 本文件是纯 C 宏定义，不依赖任何 ESP-IDF / LVGL / BSP 头文件，
 * 因此可被 PC 端单元测试直接包含。
 */
#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/* ==========================================================================
 * 一、图像与模型输入
 * ========================================================================== */
#define APP_CFG_IMG_W_PX             (320u)    /* 单位: px；[开题报告原文] QVGA 宽 */
#define APP_CFG_IMG_H_PX             (240u)    /* 单位: px；[开题报告原文] QVGA 高 */
#define APP_CFG_KP_SCORE_MIN         (0.30f)   /* 单位: 无量纲；[初值待标定] 关键点置信度门限 0.3 */
#define APP_CFG_BOX_SCORE_MIN        (0.35f)   /* 单位: 无量纲；[官方示例] score=0.35 */
#define APP_CFG_NMS_THRESH           (0.70f)   /* 单位: 无量纲；[官方示例] nms=0.7 */
#define APP_CFG_TOPK                 (5u)      /* 单位: 个；[官方示例] topk=5 */

/* ==========================================================================
 * 二、关键点平滑与插值
 * ========================================================================== */
#define APP_CFG_JUMP_TORSO_RATIO     (0.15f)   /* 单位: 倍躯干长度；[初值待标定] 单帧跳变阈值 0.15 */
#define APP_CFG_SMOOTH_WINDOW_FRAMES (5u)      /* 单位: 帧；[开题报告原文] 滑动窗口 5 帧 */
#define APP_CFG_INTERP_MAX_FRAMES    (3u)      /* 单位: 帧；[开题报告原文] 插值最多补 3 帧 */
#define APP_CFG_LIMB_RATIO_MIN       (0.80f)   /* 单位: 无量纲；[开题报告原文] 左右肢段长度比下限 */
#define APP_CFG_LIMB_RATIO_MAX       (1.25f)   /* 单位: 无量纲；[开题报告原文] 左右肢段长度比上限 */

/* ==========================================================================
 * 三、动作 FSM 与角度阈值
 * ========================================================================== */
#define APP_CFG_FSM_READY_MIN_FRAMES   (3u)     /* 单位: 帧；[初值待标定] READY 最少停留 */
#define APP_CFG_FSM_DESCEND_MIN_FRAMES (2u)     /* 单位: 帧；[初值待标定] 下降/屈臂最少停留 */
#define APP_CFG_FSM_BOTTOM_MIN_FRAMES  (2u)     /* 单位: 帧；[初值待标定] 底部最少停留 */
#define APP_CFG_FSM_ASCEND_MIN_FRAMES  (2u)     /* 单位: 帧；[初值待标定] 上升/伸展最少停留 */
#define APP_CFG_FSM_COMPLETE_MIN_FRAMES (1u)    /* 单位: 帧；[初值待标定] 完成态最少停留 */
#define APP_CFG_FSM_HOLD_MIN_FRAMES    (10u)    /* 单位: 帧；[初值待标定] 平板 HOLD 最少停留 */

#define APP_CFG_SQUAT_KNEE_BOTTOM_MAX_DEG (95.0f)  /* 单位: 度；[初值待标定] 深蹲底部膝角上限 */
#define APP_CFG_SQUAT_KNEE_TOP_MIN_DEG    (160.0f) /* 单位: 度；[初值待标定] 深蹲站立膝角下限 */
#define APP_CFG_PUSHUP_ELBOW_BOTTOM_MAX_DEG (90.0f)/* 单位: 度；[初值待标定] 俯卧撑底部肘角上限 */
#define APP_CFG_PUSHUP_ELBOW_TOP_MIN_DEG    (160.0f)/*单位: 度；[初值待标定] 俯卧撑撑起肘角下限 */
#define APP_CFG_PLANK_TRUNK_TILT_MAX_DEG (15.0f)   /* 单位: 度；[初值待标定] 平板躯干倾角上限 */
#define APP_CFG_PLANK_HIP_OFFSET_MAX_PX   (24.0f)  /* 单位: px；[初值待标定] 平板髋部允许偏移 */

/* ==========================================================================
 * 四、性能降级与资源门限
 * ========================================================================== */
#define APP_CFG_UI_SKELETON_MIN_FPS  (10u)      /* 单位: fps；[开题报告原文] UI 骨架刷新下限 */
#define APP_CFG_INFER_DEGRADE_MS     (500u)     /* 单位: ms；[开题报告原文] 单帧推理降级门限 */
#define APP_CFG_EVAL_FPS_DEGRADE     (2u)       /* 单位: fps；[开题报告原文] 有效评估帧率降级门限 */
#define APP_CFG_PSRAM_LOW_BYTES      (2U * 1024U * 1024U) /* 单位: byte；[开题报告原文] 2 MB 降级门限 */

/* ==========================================================================
 * 五、语音反馈节流
 * ========================================================================== */
#define APP_CFG_VOICE_ERR_WINDOW_MS     (10000u) /* 单位: ms；[开题报告原文] 10 s 窗口 */
#define APP_CFG_VOICE_ERR_MAX_IN_WINDOW (2u)     /* 单位: 次；[开题报告原文] 窗口内 ≤2 次错误提示 */
#define APP_CFG_PRAISE_STREAK          (3u)      /* 单位: 次；[开题报告原文] 连续 3 次正确给肯定反馈 */
#define APP_CFG_TRAIN_HINT_MAX         (20u)     /* 单位: 次；[开题报告原文] 单次训练提示总量上限 */

/* ==========================================================================
 * 六、事件总线（app_events）
 * ========================================================================== */
#define APP_CFG_EVENT_QUEUE_LEN          (32u)   /* 单位: 条；[初值待标定] 单条队列长度 */
#define APP_CFG_EVENT_SEND_TIMEOUT_MS    (0u)    /* 单位: ms；[初值待标定] 0 = 默认非阻塞 */
#define APP_CFG_EVENT_OVERFLOW_LOG_EVERY (16u)   /* 单位: 次；[初值待标定] 溢出日志限频，每 N 次打一条 */
#define APP_CFG_EVENT_DROP_OLDEST_LOW    (0u)    /* 丢弃策略：移除队首低优先级事件后重试 */
#define APP_CFG_EVENT_DROP_NEW           (1u)    /* 丢弃策略：丢弃本次新事件 */
#define APP_CFG_EVENT_DEFAULT_DROP_POLICY APP_CFG_EVENT_DROP_OLDEST_LOW

/* ==========================================================================
 * 七、模拟姿态数据源（mock_pose_source）
 * 全部为确定性常量，不含随机数；单位 px 表示 QVGA 像素坐标。
 * ========================================================================== */
#define APP_CFG_MOCK_FRAME_INTERVAL_MS (100u)   /* 单位: ms；[初值待标定] 合成帧时间间隔 */

#define APP_CFG_MOCK_READY_FRAMES      (4u)     /* 单位: 帧；[初值待标定] READY 段长 */
#define APP_CFG_MOCK_DESCEND_FRAMES    (6u)     /* 单位: 帧；[初值待标定] 下降/屈臂段长 */
#define APP_CFG_MOCK_BOTTOM_FRAMES     (4u)     /* 单位: 帧；[初值待标定] 底部段长 */
#define APP_CFG_MOCK_ASCEND_FRAMES     (6u)     /* 单位: 帧；[初值待标定] 上升/伸展段长 */
#define APP_CFG_MOCK_COMPLETE_FRAMES   (2u)     /* 单位: 帧；[初值待标定] 完成段长 */
#define APP_CFG_MOCK_HOLD_FRAMES       (20u)    /* 单位: 帧；[初值待标定] 平板保持段长 */
#define APP_CFG_MOCK_ERR_OFFSET_FRAMES (2u)     /* 单位: 帧；[初值待标定] 错误注入相对阶段起点的偏移 */
#define APP_CFG_MOCK_ERR_FRAMES        (2u)     /* 单位: 帧；[初值待标定] 错误持续帧数 */
#define APP_CFG_MOCK_LOST_KP_OFFSET    (1u)     /* 单位: 帧；[初值待标定] 关键点丢失注入偏移 */

#define APP_CFG_MOCK_CX_PX               (160.0f) /* 单位: px；[初值待标定] 人体中心 x */
#define APP_CFG_MOCK_SHOULDER_HALF_PX    (26.0f)  /* 单位: px；[初值待标定] 半肩宽 */
#define APP_CFG_MOCK_HIP_HALF_PX         (16.0f)  /* 单位: px；[初值待标定] 半髋宽 */
#define APP_CFG_MOCK_HEAD_OFFSET_PX      (22.0f)  /* 单位: px；[初值待标定] 鼻尖相对肩线高度 */
#define APP_CFG_MOCK_EYE_OFFSET_PX       (5.0f)   /* 单位: px；[初值待标定] 眼相对鼻尖 x 偏移 */
#define APP_CFG_MOCK_EAR_OFFSET_PX       (10.0f)  /* 单位: px；[初值待标定] 耳相对鼻尖 x 偏移 */
#define APP_CFG_MOCK_EYE_DOWN_PX         (3.0f)   /* 单位: px；[初值待标定] 眼相对鼻尖 y 偏移 */
#define APP_CFG_MOCK_TRUNK_LEN_PX        (52.0f)  /* 单位: px；[初值待标定] 肩线到髋线基准距离 */
#define APP_CFG_MOCK_THIGH_LEN_PX        (34.0f)  /* 单位: px；[初值待标定] 大腿投影长度 */
#define APP_CFG_MOCK_SHIN_LEN_PX         (34.0f)  /* 单位: px；[初值待标定] 小腿投影长度 */
#define APP_CFG_MOCK_UPPER_ARM_LEN_PX    (26.0f)  /* 单位: px；[初值待标定] 上臂投影长度 */
#define APP_CFG_MOCK_FOREARM_LEN_PX      (26.0f)  /* 单位: px；[初值待标定] 前臂投影长度 */
#define APP_CFG_MOCK_STAND_SHOULDER_Y_PX (56.0f)  /* 单位: px；[初值待标定] 站立时肩线 y */
#define APP_CFG_MOCK_SQUAT_HIP_DROP_PX   (34.0f)  /* 单位: px；[初值待标定] 深蹲底部髋部下沉量 */
#define APP_CFG_MOCK_SHOULDER_DROP_PX    (26.0f)  /* 单位: px；[初值待标定] 动作底部肩线下沉量（合成幅度参数） */
#define APP_CFG_MOCK_LEG_COMPRESS_RATIO  (0.5f)   /* 单位: 无量纲；[初值待标定] 下蹲时腿部投影压缩系数 */
#define APP_CFG_MOCK_ARM_BASE_RATIO      (0.5f)   /* 单位: 无量纲；[初值待标定] 手臂基准伸展系数 */
#define APP_CFG_MOCK_ARM_BEND_RATIO      (0.5f)   /* 单位: 无量纲；[初值待标定] 手臂随幅度的弯曲系数 */
#define APP_CFG_MOCK_ARM_SPREAD_RATIO    (0.5f)   /* 单位: 无量纲；[初值待标定] 手臂外展相对半肩宽系数 */
#define APP_CFG_MOCK_KNEE_VALGUS_PX      (12.0f)  /* 单位: px；[初值待标定] 膝内扣注入量（典型错误） */
#define APP_CFG_MOCK_TRUNK_SAG_PX        (10.0f)  /* 单位: px；[初值待标定] 塌腰注入量（典型错误） */
#define APP_CFG_MOCK_HIP_RAISE_PX        (14.0f)  /* 单位: px；[初值待标定] 撅臀注入量（典型错误） */

#define APP_CFG_MOCK_KP_SCORE        (0.92f)      /* 单位: 无量纲；[初值待标定] 正常关键点置信度 */
#define APP_CFG_MOCK_KP_SCORE_LOST   (0.05f)      /* 单位: 无量纲；[初值待标定] 丢失点置信度，须低于 KP_SCORE_MIN */
#define APP_CFG_MOCK_BOX_SCORE       (0.88f)      /* 单位: 无量纲；[初值待标定] 合成检测框分数 */
#define APP_CFG_MOCK_PREPROCESS_US   (3000u)      /* 单位: us；[初值待标定] 合成预处理耗时 */
#define APP_CFG_MOCK_INFER_US        (42000u)     /* 单位: us；[初值待标定] 合成推理耗时 */
#define APP_CFG_MOCK_POSTPROCESS_US  (2000u)      /* 单位: us；[初值待标定] 合成后处理耗时 */

/* 编译期一致性自检：丢失点分数必须低于有效门限，否则「关键点丢失」样例无效。
 * 用 C11 _Static_assert 而非 #if —— 预处理指令不支持浮点常量比较。 */
_Static_assert(APP_CFG_MOCK_KP_SCORE_LOST < APP_CFG_KP_SCORE_MIN,
               "APP_CFG_MOCK_KP_SCORE_LOST must be lower than APP_CFG_KP_SCORE_MIN");

#endif /* APP_CONFIG_H */
