/*
 *  app_config.h —— 全局阈值与常量的唯一出处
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
/* 单帧跳变阈值：3~4 fps 实测下，一次 1.5 s 深蹲每帧实际位移常达 10~15 px，
 * 而躯干长在 240x240 画面里只有 50~70 px -> 0.15 倍的限幅（7~10 px）
 * 会把真实动作每一帧都判成「跳变」并拉回上一帧，角度直接卡住不动。
 * 0.35 倍（17~24 px）既能放过真人动作，又能挡住 YOLO 的错点跳变。 */
#define APP_CFG_JUMP_TORSO_RATIO     (0.35f)   /* 单位: 倍躯干长度；[已按 3~4 fps 实测调整] */
#define APP_CFG_SMOOTH_WINDOW_FRAMES (5u)      /* 单位: 帧；[开题报告原文] 滑动窗口 5 帧 */
#define APP_CFG_INTERP_MAX_FRAMES    (3u)      /* 单位: 帧；[开题报告原文] 插值最多补 3 帧 */
#define APP_CFG_LIMB_RATIO_MIN       (0.80f)   /* 单位: 无量纲；[开题报告原文] 左右肢段长度比下限 */
#define APP_CFG_LIMB_RATIO_MAX       (1.25f)   /* 单位: 无量纲；[开题报告原文] 左右肢段长度比上限 */

/* ==========================================================================
 * 三、动作 FSM 与角度阈值
 * ========================================================================== */
#define APP_CFG_FSM_READY_MIN_FRAMES   (3u)     /* 单位: 帧；[初值待标定] READY 最少停留 */
#define APP_CFG_FSM_DESCEND_MIN_FRAMES (2u)     /* 单位: 帧；[初值待标定] 下降/屈臂最少停留 */
#define APP_CFG_FSM_BOTTOM_MIN_FRAMES  (3u)     /* 单位: 帧；[需用验证集标定] 提示词 2：底部持续 >=3 帧 */
#define APP_CFG_FSM_ASCEND_MIN_FRAMES  (2u)     /* 单位: 帧；[初值待标定] 上升/伸展最少停留 */
#define APP_CFG_FSM_COMPLETE_MIN_FRAMES (1u)    /* 单位: 帧；[初值待标定] 完成态最少停留 */
#define APP_CFG_FSM_HOLD_MIN_FRAMES    (10u)    /* 单位: 帧；[初值待标定] 平板 HOLD 最少停留 */

/* ==========================================================================
 * 三-B、时间语义门限（本机推理只有 3~4 fps 且随负载波动，帧数门限不可复现）
 *
 * 原 *_MIN_FRAMES / *_WINDOW_FRAMES 的语义随帧率漂移：3 帧在 4.2 fps 下是 710 ms，
 * 在 3.0 fps 下是 1000 ms。下面这套毫秒门限由 pose_fsm 直接使用，帧数宏仅作为
 * 「3.5 fps 下的等效值」保留（论文里做对照时可以引用）。
 * ========================================================================== */
/* 阶段停留门限（毫秒）。
 * 重要：本机每帧约 250~330 ms，一次深蹲只有 5~7 帧 —— 如果每个阶段都要求
 * 「停留 N 帧/几百毫秒」，一次 rep 的确认成本会超过动作本身（原来的 3+2+3+2 帧
 * 合计约 2.8 s，比一次深蹲还长，导致漏计）。因此这里只对「底部真的停住」保留
 * 门限，其余阶段单帧即可迁移；抗抖动交给错误持续确认（ERR_CONFIRM_MS）与
 * 5 帧滑动平均，而不是靠拖长每个阶段。 */
#define APP_CFG_FSM_READY_MIN_MS        (0u)     /* 不在 READY 上耗时 */
#define APP_CFG_FSM_DESCEND_MIN_MS      (0u)     /* 单帧即可下放 */
#define APP_CFG_FSM_BOTTOM_MIN_MS       (300u)   /* 底部停住（>=1 帧 @3.5fps），防止"抖一下"就算一次 */
#define APP_CFG_FSM_ASCEND_MIN_MS       (0u)     /* 单帧即可上起 */
#define APP_CFG_FSM_COMPLETE_MIN_MS     (0u)
#define APP_CFG_FSM_HOLD_MIN_MS         (0u)     /* 平板支撑由 hold_ms 连续计时，不需要确认门限 */
/* 运动方向判定改成速度门限（deg/s），不再依赖帧率。原 2°/帧 @3.5fps ≈ 7°/s。 */
#define APP_CFG_EVAL_DIR_MIN_DEG_PER_S  (7.0f)   /* 单位: 度/秒；[需用验证集标定] */
/* 错误必须持续这么久才计入 error_mask：低帧率下单帧误检不再直接扣分。 */
#define APP_CFG_EVAL_ERR_CONFIRM_MS     (600u)   /* 单位: ms；[需用验证集标定] */
/* 错误/阶段确认的「帧数兜底」：满足 时间门限 或 连续帧数 任一即确认。
 * 本机 3~4 fps（250~330 ms/帧）时 2 帧 ≈ 500~660 ms，与 600 ms 等价；
 * mock 源 10 fps（100 ms/帧）时 2 帧 = 200 ms，保证单元测试与演示仍能检出 2 帧错误。 */
#define APP_CFG_EVAL_ERR_CONFIRM_FRAMES (2u)     /* 单位: 帧；错误连续帧数兜底 */
#define APP_CFG_FSM_MIN_CONFIRM_FRAMES  (2u)     /* 单位: 帧；阶段停留帧数兜底 */
/* 两帧间隔超过此值视为掉帧：不做方向判定，也不沿用旧的插值历史。 */
#define APP_CFG_EVAL_FRAME_GAP_MAX_MS   (600u)   /* 单位: ms；[初值待标定] */

/* 深蹲 / 俯卧撑的相位阈值。
 * 2026-11-23 放宽：真人在 2D QVGA 下站立膝角常测到 150~170、蹲底 100~115（透视 + 关键点
 * 抖动），原来的 95/160 组合几乎只有标准示范动作才满足，导致「很少成功计数」。
 * 现在改为「蹲到大腿接近平行即算到位、回到接近站立即算完成」，深度不够由幅度分项
 * （RANGE_SHORT）提示，而不是直接拒绝计数。 */
#define APP_CFG_SQUAT_KNEE_BOTTOM_MAX_DEG (115.0f) /* 单位: 度；底部 <115 认为到位 */
#define APP_CFG_SQUAT_KNEE_TOP_MIN_DEG    (145.0f) /* 单位: 度；站立 >=145 认为完成 */
#define APP_CFG_PUSHUP_ELBOW_BOTTOM_MAX_DEG (110.0f)/* 单位: 度；肘角 <110 认为到位 */
#define APP_CFG_PUSHUP_ELBOW_TOP_MIN_DEG    (145.0f)/* 单位: 度；肘角 >=145 认为完成 */
/* 相位滞回：相邻相位阈值之间留死区，避免角度在阈值附近抖动时相位来回跳。
 * 取值要 << (top - bottom)，否则会在中间地带"粘住"。 */
#define APP_CFG_FSM_HYST_DEG              (8.0f)   /* 单位: 度 */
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

/* ---- 语音提示（2026-11-26，见 docs §15.34） ----
 * 素材：16 kHz / 16 bit / 单声道 PCM，Windows 中文 TTS 离线生成后 EMBED_FILES 嵌入。
 * 播放：16k 单声道 → 线性插值到 48k 立体声 → ES8389。
 * 资源：带宽 0.183 MB/s（相对 LCD bounce 34.6 MB/s 可忽略）；CPU <1%（大部分时间阻塞在 I2S DMA）。
 *
 * 任务放 core0 而不是 core1：训练页 core1 已被推理占满（~99.7%），
 * core0 的 92.4% 里还够塞 1~2%。优先级 2 低于 LVGL(5) 与 video_grab(3)，
 * 播报永远不会抢 UI 的时间片；空闲时永久阻塞在队列上 → 稳态 0% CPU。 */
#define APP_CFG_VOICE_ENABLE            (1)
#define APP_CFG_VOICE_TASK_CORE         (0)
#define APP_CFG_VOICE_TASK_PRIO         (2)
#define APP_CFG_VOICE_TASK_STACK_BYTES  (6144)
#define APP_CFG_VOICE_QUEUE_LEN         (6)
/* 同一条短语在这个窗口内不重复播（推理 3~4 fps，错误会连发）。 */
#define APP_CFG_VOICE_MIN_REPEAT_MS     (1500u)
#define APP_CFG_VOICE_VOLUME            (70)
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

/* ==========================================================================
 * 八、UI 段常量（第 1 段追加；仅新增宏，未改动以上任何既有宏/字段）
 * ========================================================================== */
#define APP_CFG_UI_HEIGHT_MIN_CM        (140u)   /* 单位: cm；[开题报告原文] 身高下限 */
#define APP_CFG_UI_HEIGHT_MAX_CM        (210u)   /* 单位: cm；[开题报告原文] 身高上限 */
#define APP_CFG_UI_HEIGHT_DEFAULT_CM    (170u)   /* 单位: cm；[开题报告原文] 默认身高 */
#define APP_CFG_UI_HEIGHT_STEP_CM       (1u)     /* 单位: cm；[开题报告原文] 加减步长 */

/* 训练页布局：左侧 450x450 视频显示区域，外围 466x466 装饰框，右侧 320px 放参数。
 * 摄像头 240x240 是正方形，等比缩放进 450x450 画布居中显示，装饰框包围画布。 */
#define APP_CFG_UI_CANVAS_W_PX          (450u)   /* 单位: px；[用户修改意见] 视频显示区域宽；<480 且 >=160 的偶数 */
#define APP_CFG_UI_CANVAS_H_PX          (450u)   /* 单位: px；[用户修改意见] 视频显示区域高 */
#define APP_CFG_UI_CANVAS_X_PX          (15)     /* 单位: px；[设计推导] 装饰框位置(7)+内边距(8) */
#define APP_CFG_UI_CANVAS_Y_PX          (15)     /* 单位: px；[设计推导] 同上；右/下边界 15+450=465<=479，不侵入看板 */

/* 装饰框几何参数：包围视频显示区域，颜色复用皮肤常量，不新增平行色系。 */
#define APP_CFG_UI_DECO_W_PX            (466u)   /* 单位: px；[用户修改意见] 装饰框宽 */
#define APP_CFG_UI_DECO_H_PX            (466u)   /* 单位: px；[用户修改意见] 装饰框高 */
#define APP_CFG_UI_DECO_X_PX            (7)      /* 单位: px；[设计推导] 居中于左侧 480px 区域 (480-466)/2 */
#define APP_CFG_UI_DECO_Y_PX            (7)      /* 单位: px；[设计推导] 同上 */
#define APP_CFG_UI_DECO_PADDING_PX      (8)      /* 单位: px；[设计推导] 装饰框与画布间隙 (466-450)/2，满足 >=8px */
#define APP_CFG_UI_DECO_BORDER_W_PX     (2)      /* 单位: px；[设计推导] 边框宽度，满足 1~3px */
#define APP_CFG_UI_DECO_RADIUS_PX       (20)     /* 单位: px；[设计推导] 圆角半径，>画布圆角 APP_CFG_UI_SKIN_RADIUS(16) */

/* 视频预览：摄像头实际输出 240x240 RGB565LE
 * （sdkconfig: CONFIG_CAMERA_OV3660_DVP_RGB565_BE_240X240_24FPS），
 * 等比缩放进 450x450 画布（居中显示），骨架用同一套变换叠加，两者严格对齐。 */
#define APP_CFG_UI_COUNTDOWN_SEC        (3u)     /* 单位: s；[初值待标定] 训练页「开始」后的倒计时秒数 */
#define APP_CFG_UI_VIDEO_FPS            (15u)    /* 单位: fps；[初值待标定] 视频+骨架合成刷新率 */
#define APP_CFG_UI_VIDEO_SWAP_RGB565    (0u)     /* 0=直接拷贝；1=字节交换（实机偏色时改为 1） */

/* ============================ 俯卧撑/平板：推理输入旋转 90° ============================
 * 现象：YOLO11n-pose 对方位敏感，人"横躺"在画面里时 hit/miss 明显变差
 *      （俯卧撑/平板支撑时人体就是横的）。
 * 做法：只把**推理输入**旋转 90°（让模型看到"竖着的人"），模型输出的关键点再
 *      反变换回原图坐标。所以：
 *        - 视频预览不旋转（用户看到的还是正常的横卧人体）
 *        - 骨架仍画在原图坐标系（不会"扭着"）
 *        - pose_eval / 角度计算 / 评分逻辑完全不动（它们只看关键点坐标）
 * 深蹲（WORKOUT_SQUAT）不旋转，行为与改动前一致。
 * ==================================================================================== */
#ifndef APP_CFG_POSE_ROT90_ENABLE
#define APP_CFG_POSE_ROT90_ENABLE       (1u)     /* 1=俯卧撑/平板启用旋转推理；0=关闭 */
#endif
#ifndef APP_CFG_POSE_ROT90_CLOCKWISE
#define APP_CFG_POSE_ROT90_CLOCKWISE    (1u)     /* 1=顺时针：人需"头朝左"横卧才能被转成头朝上
                                                  * 0=逆时针：人需"头朝右"横卧
                                                  * 换方向只需改这一个值，UI 提示文案会跟着变 */
#endif

/* ======================== 训练页错误提示去抖（2026-11-25） ========================
 * 现象：warn_mask 每帧都可能变（推理只有 3~4 fps），标签跟着闪，根本读不清。
 * 做法：9 个错误位各维护一个"分数"：命中的帧 +RISE，未命中的帧 -DECAY（下限 0），
 *      只显示分数最高且 >= MIN_SCORE 的那一位。上升快、下降慢 =>
 *      真实错误立刻出现，抖动时停留在分值最高的一条而不是来回跳。
 * 3~4 fps 下的时间感：RISE=2/DECAY=1 时连续 2 帧命中就显示，
 *      连续 4 帧不命中才清除（约 1~1.3 s）。
 * ================================================================================ */
#define APP_CFG_UI_ERR_HINT_RISE        (3u)     /* 命中一帧加分
                                                  * 2026-11-25: 2 -> 3。
                                                  * MIN_SCORE=3 时 0→3 一帧即可显示，配合 DECAY=1
                                                  * 分值爬得更快，断续的真实错误更容易越过阈值。 */
#define APP_CFG_UI_ERR_HINT_DECAY       (1u)     /* 未命中一帧扣分 */
#define APP_CFG_UI_ERR_HINT_MIN_SCORE   (3u)     /* 低于此分不显示（抖动过滤阈值）
                                                  * 2026-11-25: 4 -> 3。
                                                  * 4 分时"真实但断续"的错误推不上去，提示偏安静；
                                                  * 3 分下连续 2 帧命中即可显示（0→2→3）。
                                                  * 代价：A/B 交替抖动偶尔也能到 3（会短暂切一下），
                                                  * 但配合 DECAY=1 的清退，观感仍比改动前稳定。 */
/* 运动页画面上下翻转开关。source_buf 现在由摄像头侧直接输出正立画面（只做
 * 水平镜像），模型识别的就是它；因此这里必须为 0，不再做显示层翻转，
 * 否则画面会被翻成倒立且与模型输入不一致。若改回旧的 180° 快照才需要设 1。 */
#define APP_CFG_UI_VIDEO_FLIP_V         (0u)
/* 训练页视频缩放是否优先走 PPA SRM 硬件：240x240 -> 450x450 等比放大交给 PPA，
 * 省掉 202500 像素/帧的 CPU 逐像素查表。以下情况自动回退软件路径：
 * 画布有行内 padding、需要上下翻转、PPA 客户端注册失败或传输返回错误。 */
#define APP_CFG_UI_VIDEO_PPA_SCALE      (1u)
/* 训练页视频采集任务：只做「取帧 -> 发布」，与推理任务彻底解耦，
 * 使画面帧率不再被单帧 ~235 ms 的模型前向拖住。 */
#define APP_CFG_UI_VIDEO_GRAB_PRIO      (5u)     /* 单位: 级；采集任务优先级（高于推理 4） */
#define APP_CFG_UI_VIDEO_GRAB_CORE      (0)      /* 采集任务绑核 0，与 LVGL 渲染同核 */
/* 推理任务绑核：235 ms 的前向独占一个核，避免拖慢采集/渲染。 */
#define APP_CFG_INFER_TASK_CORE         (1)
/* 性能实测辅助：1 = 开机直接进入训练页并开始推理（跳过触摸交互）。
 * 当前默认 0：上电停在「选择页」，由用户点进训练页（正式交付形态）。
 * 排查问题时临时改 1 可跳过触摸交互（部分板子 GT911 会报 I2C 超时，点不动）。 */
#define APP_CFG_UI_AUTOSTART_TRAINING   (0u)
/* 推理链路逐轮诊断（[infer] 日志）：默认关闭；排查「有帧拿不到 / 单轮过慢」时改 1。 */
#define APP_CFG_UI_INFER_DIAG           (0u)
/* 启动时是否打印 ESP-DL 每层 latency（dl::Model::profile(true)）。
 * 默认关闭：那 1300+ 行日志会占满 core1 约 5 秒，触发 task_wdt 并让开机画面闪一下。
 * 需要做算子级性能分析时临时改 1。
 *
 * A/B 实测结论（2026-11-22，本板）：
 *   CONFIG_SPIRAM_RODATA=y (默认)  -> net ≈ 283~291 ms
 *   CONFIG_SPIRAM_RODATA=n         -> net ≈ 1972 ms（慢约 7 倍，常量回 80MHz flash）
 * 因此 SPIRAM_RODATA / SPIRAM_XIP_FROM_PSRAM 都应保持 y，不要为省 IRAM 关掉它们。 */
#define APP_CFG_MODEL_PROFILE_AUTO      (0u)
#define APP_CFG_UI_INFO_X_PX            (480)    /* 单位: px；右侧参数区起点 x(=视频框右边界) */
#define APP_CFG_UI_INFO_W_PX            (320)    /* 单位: px；右侧参数区宽度(800-480) */
#define APP_CFG_UI_DOT_RADIUS_PX        (3u)     /* 单位: px；[初值待标定] 关键点圆点半径 */
#define APP_CFG_UI_LINE_WIDTH_PX        (2u)     /* 单位: px；[初值待标定] 骨骼线宽 */

#define APP_CFG_UI_REFRESH_LOG_MS       (5000u)  /* 单位: ms；[初值待标定] 姿态链路诊断日志周期（不刷屏） */
#define APP_CFG_UI_EVENT_RECV_TIMEOUT_MS (0u)    /* 单位: ms；[初值待标定] 队列接收 0=非阻塞 */
#define APP_CFG_UI_MOCK_TASK_STACK      (4096u)  /* 单位: byte；[初值待标定] mock 任务栈 */
#define APP_CFG_UI_MOCK_TASK_PRIO       (4u)     /* 单位: 级；[初值待标定] mock 任务优先级 */
#define APP_CFG_UI_WORKOUT_QUEUE_LEN    (16u)    /* 单位: 条；[初值待标定] 本段事件队列长度 */

#define APP_CFG_UI_COLOR_LEFT           (0x3B82F6u) /* 单位: RGB565 显示色；[初值待标定] 左侧骨骼 */
#define APP_CFG_UI_COLOR_RIGHT          (0xEF4444u) /* 单位: RGB565 显示色；[初值待标定] 右侧骨骼 */
#define APP_CFG_UI_COLOR_MID            (0x22C55Eu) /* 单位: RGB565 显示色；[初值待标定] 中线骨骼 */
#define APP_CFG_UI_COLOR_BG             (0x101820u) /* 单位: RGB565 显示色；[初值待标定] 画布背景 */
#define APP_CFG_UI_COLOR_PANEL          (0x1E293Bu) /* 单位: RGB565 显示色；[初值待标定] 面板 */
#define APP_CFG_UI_COLOR_SELECTED       (0xF59E0Bu) /* 单位: RGB565 显示色；[初值待标定] 选中态 */
#define APP_CFG_UI_COLOR_TEXT           (0xFFFFFFu) /* 单位: RGB565 显示色；[初值待标定] 文字 */

/* ==========================================================================
 * 九、健身 UI 外观常量（LVGL 原生绘制，无外部图片/字库依赖）
 * 参考配色（已固化为独立常量）：bg_Secondary 0x303030、border_Primary 0x6D777E、
 * Orange 0xF4A261、Green 0x39D254、Red 0xE63946、fg_Primary 0xFFFFFF。
 * ========================================================================== */
#define APP_CFG_UI_SKIN_BG             (0x20242Au) /* 页面底色（背景图上叠加） */
#define APP_CFG_UI_SKIN_HEADER         (0x141820u) /* 顶栏 / 状态条 */
#define APP_CFG_UI_SKIN_PANEL          (0x303842u) /* 卡片、信息面板 */
#define APP_CFG_UI_SKIN_PANEL_DARK     (0x242A32u) /* 内层面板 */
#define APP_CFG_UI_SKIN_BORDER         (0x6D777Eu) /* 面板描边 */
#define APP_CFG_UI_SKIN_ACCENT         (0xF4A261u) /* 橙色强调：选中态 / 主按钮 */
#define APP_CFG_UI_SKIN_ACCENT_DARK    (0x8A5C36u) /* 强调色暗部 */
#define APP_CFG_UI_SKIN_OK             (0x39D254u) /* 达标 / 正常 */
#define APP_CFG_UI_SKIN_WARN           (0xE63946u) /* 错误提示 */
#define APP_CFG_UI_SKIN_TEXT           (0xFFFFFFu) /* 主文字 */
#define APP_CFG_UI_SKIN_TEXT_DIM       (0xB8C0C6u) /* 次要文字 */
#define APP_CFG_UI_SKIN_RADIUS         (16)        /* 单位: px；卡片/按钮圆角 */
#define APP_CFG_UI_SKIN_RADIUS_LG      (28)        /* 单位: px；主 CTA 圆角 */
#define APP_CFG_UI_SKIN_GRAD           (0x101820u) /* 背景竖向渐变底色（替代已删除的咖啡机背景图） */
#define APP_CFG_UI_SKIN_BG_IMG_OPA     (60)        /* 保留兼容：不再使用背景图 */

/* ==========================================================================
 * 十、姿态评估阈值与消融开关（第 2 段；全部 [需用验证集标定]）
 * 论文消融实验：把下面的 *_ENABLED 改成 0 即可单独关闭某一级处理；
 * APP_CFG_EVAL_KP_SCORE_OVERRIDE 设为 0 表示沿用 APP_CFG_KP_SCORE_MIN，
 * 设为 0.2f / 0.4f 即为置信度门限对照实验。
 * ========================================================================== */
/* 用 #ifndef 包装，便于 PC 消融实验用 -DAPP_CFG_EVAL_XXX=0 覆盖，
 * 无需改动本文件；工程默认构建仍是全开。 */
#ifndef APP_CFG_EVAL_FILTER_ENABLED
#define APP_CFG_EVAL_FILTER_ENABLED       (1u)
#endif
#ifndef APP_CFG_EVAL_GATE_ENABLED
#define APP_CFG_EVAL_GATE_ENABLED        (1u)      /* 步骤 1：置信度剔除 */
#endif
#ifndef APP_CFG_EVAL_INTERP_ENABLED
#define APP_CFG_EVAL_INTERP_ENABLED      (1u)      /* 步骤 1：相邻帧线性插值 */
#endif
#ifndef APP_CFG_EVAL_LIMB_ENABLED
#define APP_CFG_EVAL_LIMB_ENABLED        (1u)      /* 步骤 2：肢段长度约束 */
#endif
#ifndef APP_CFG_EVAL_JUMP_ENABLED
#define APP_CFG_EVAL_JUMP_ENABLED        (1u)      /* 步骤 3：限幅滤波 */
#endif
/* 连续丢检多少帧后彻底隐藏骨架。3~4 fps 下 2 帧 ≈ 0.5~0.7 s：
 * 单帧漏检时骨架保持原样（不再"闪一下消失"），连续丢检超过它才清空
 * （避免真的没人时骨架永久卡在屏幕上不动）。 */
#define APP_CFG_POSE_HOLD_FRAMES     (2u)

/* 开机时序：模型加载完成后、启动显示/触摸之前的稳定延时（ms）。
 * 2026-11-24 新增：模型会把 4 MB 权重从 flash 突发搬到 PSRAM，电源与总线在
 * 这之后短时间内仍处于"最忙"状态；紧接着初始化 RGB LCD 与 GT911（GT911 的
 * RST 与 BOOT 键 / esptool RTS 共用 GPIO61）容易撞出偶发 I2C timeout。
 * 用户明确表示"开机慢几百 ms 没事"，这里给足 300 ms。 */
#ifndef APP_CFG_BOOT_SETTLE_AFTER_MODEL_MS
#define APP_CFG_BOOT_SETTLE_AFTER_MODEL_MS (300u)
#endif

/* ---- 骨架插帧（体感提速，不改推理）----------------------------------
 * 推理 3 fps（每帧 332 ms），但 LVGL 定时器 15 fps（66 ms）。
 * 用最近两帧关键点的位移速度做**有限外推**，把骨架画到"当前时刻应在的位置"，
 * 观感从 3 fps 变成 ~15 fps 的连续运动；推理链路与角度计算完全不动。
 * 外推时长上限取略小于一个推理周期，避免越过真实位置后回弹（过冲抖动）。 */
#ifndef APP_CFG_POSE_INTERP_ENABLED
#define APP_CFG_POSE_INTERP_ENABLED     (1u)
#endif
#define APP_CFG_POSE_EXTRAP_MAX_MS      (300u)  /* 单位: ms；[可调] 最大外推时长 */
#define APP_CFG_POSE_INTERP_MIN_DT_MS   (30u)   /* 单位: ms；两帧间隔小于它不估速度 */
#define APP_CFG_POSE_INTERP_MAX_DT_MS   (1500u) /* 单位: ms；间隔大于它视为掉帧，不外推 */
/* 噪声门限（2026-11-24 修复"插帧把抖动放大成乱飘"）：
 * 静止时相邻两帧的位移主要来自 YOLO 噪声（±3~6 px），如果照样外推，
 * 就会把噪声乘上 k 倍变成肉眼可见的"飘"。三道保护：
 *   1) 位移 < 死区      -> 视为静止抖动，**一律不外推**（直接画当前帧）
 *   2) 位移 > 上限      -> 多半是错点/跳变，也不外推（交给滤波层）
 *   3) 外推强度 0.5     -> 只走一半时间，宁可慢一点也不要过冲。 */
#define APP_CFG_POSE_EXTRAP_DEADBAND_PX (4.0f)  /* 单位: px；小于它不外推 */
#define APP_CFG_POSE_EXTRAP_MAX_STEP_PX (45.0f) /* 单位: px；大于它视为错点，不外推 */
#define APP_CFG_POSE_EXTRAP_GAIN        (0.5f)  /* 单位: 无量纲；外推强度(0~1) */

#ifndef APP_CFG_EVAL_EMA_ENABLED
/* 一阶指数移动平均（EMA）：3~4 fps 下 5 帧窗口平均会带来 1.2~1.7 s 延迟，
 * 骨架看着"慢半拍"；EMA 的延迟约 1 帧（0.3 s），既压得住 YOLO ±10 px 的抖动，
 * 又不会让动作拖影。 */
#define APP_CFG_EVAL_EMA_ENABLED         (1u)      /* 步骤 4'：EMA 平滑（默认开） */
#endif
/* ---- 自适应 EMA（One-Euro 思路）----------------------------------------
 * 固定 alpha 有个绕不过去的矛盾：alpha 小则静止时稳、快速动作拖影；
 * alpha 大则跟手、静止时抖。这里改成**按速度自适应**：
 *   静止（< SPEED_LO）  -> alpha_min，强平滑，抹掉 ±5 px 抖动
 *   快速（> SPEED_HI）  -> alpha_max，几乎直通，深蹲/挥手不拖影
 * 中间线性过渡。
 * alpha 还要按帧间隔做时间归一化：3 fps 与掉帧到 1 fps 时，
 * 同样的 alpha 意味着完全不同的时间常数，必须换算成「等效 dt」。 */
#define APP_CFG_FILTER_EMA_ALPHA_MIN     (0.25f)   /* 静止时的新值权重（越小越稳） */
#define APP_CFG_FILTER_EMA_ALPHA_MAX     (0.85f)   /* 快速时的新值权重（0.95 太直通，会把残余噪声透传，2026-11-24 下调） */
/* 分段依据用「每帧位移 px」而不是 px/s：
 * px/s 在 dt 异常（掉帧后的重复帧、时间戳抖动）时会虚高几十倍，
 * 直接冲到 alpha_max，平滑等于失效 —— 现场表现就是"骨架乱飘"。 */
#define APP_CFG_FILTER_STEP_LO_PX        (2.5f)    /* 单位: px/帧；低于此视为静止 */
#define APP_CFG_FILTER_STEP_HI_PX        (25.0f)   /* 单位: px/帧；高于此视为快速（深蹲膝点 30~60） */
#define APP_CFG_FILTER_EMA_REF_MS        (332u)    /* 单位: ms；时间归一化基准（≈本机一帧） */
/* ---- 离群点剔除（Hampel）----------------------------------------------
 * 单帧错点如果只靠"限幅拉回"，连续错几帧就会被慢慢拖过去。
 * 这里用「偏差 > K × 该点近期典型偏差 + 最小像素」判定为离群，直接丢弃该点本帧
 * （保持 EMA 位置），比硬限幅更早、更彻底地挡住错点。
 * 典型偏差会跟着动作幅度自适应，所以不会把真实的深蹲/挥手误判成离群。 */
#define APP_CFG_FILTER_OUTLIER_K         (3.0f)    /* 单位: 倍；偏差超过 K 倍典型偏差 */
#define APP_CFG_FILTER_OUTLIER_MIN_PX    (12.0f)   /* 单位: px；且至少超过这个像素才判离群 */
/* 连续被拒多少帧后**强制接受**（2026-11-24 修复"关键点定死在某个坐标"）：
 * 只靠"离群就丢弃、且不更新典型偏差"会死锁 —— 静止久了 ema_dev 很小（阈值≈13 px），
 * 一旦真的开始做动作（每帧 24~40 px）就每帧都被判离群、被丢弃、ema 不动，
 * 于是 dev 永远那么大、永远被拒 → 关键点"钉"在原坐标。
 * 现在允许最多被拒 MAX_REJECT 帧，之后强制接受并把典型偏差重估为该次位移
 * （说明这是真实运动，不是错点）。单帧错点仍然会被挡住（它只错 1 帧）。 */
#define APP_CFG_FILTER_OUTLIER_MAX_REJECT (1u)     /* 单位: 帧；连续被拒超过它就强制接受 */

#ifndef APP_CFG_EVAL_SMOOTH_ENABLED
/* 3~4 fps 实测下窗口 5 帧 = 1.2~1.7 s 延迟：骨架已经蹲到底，角度还停在半路，
 * 且均值永远抹掉真实极值（看不清蹲得多深）。默认关闭，抖动交给限幅 + 肢长约束。
 * 若将来推理回到 10 fps 以上，可用 -DAPP_CFG_EVAL_SMOOTH_ENABLED=1 打开做消融。 */
#define APP_CFG_EVAL_SMOOTH_ENABLED      (0u)      /* 步骤 4：5 帧滑动平均（默认关） */
#endif
#ifndef APP_CFG_EVAL_MULTI_FRAME_CONFIRM
#define APP_CFG_EVAL_MULTI_FRAME_CONFIRM (1u)      /* FSM 多帧确认；0=单帧即迁移 */
#endif
#ifndef APP_CFG_EVAL_KP_SCORE_OVERRIDE
#define APP_CFG_EVAL_KP_SCORE_OVERRIDE   (0.0f)    /* 0=用 APP_CFG_KP_SCORE_MIN；消融可填 0.2/0.4 */
#endif

#define APP_CFG_EVAL_HEIGHT_DEFAULT_CM     (170.0f)/* 单位: cm；[需用验证集标定] 用户未输入时的默认身高 */
#define APP_CFG_EVAL_SCALE_MIN_PX_PER_CM   (0.5f)  /* 单位: px/cm；[需用验证集标定] 标定合理下限 */
#define APP_CFG_EVAL_SCALE_MAX_PX_PER_CM   (8.0f)  /* 单位: px/cm；[需用验证集标定] 标定合理上限 */
#define APP_CFG_EVAL_MIN_VALID_KP          (9u)    /* 单位: 个；[需用验证集标定] 少于此数报关键点丢失 */
#define APP_CFG_EVAL_DIR_MIN_DEG           (2.0f)  /* [已废弃] 帧率相关；方向判定改用 APP_CFG_EVAL_DIR_MIN_DEG_PER_S（deg/s） */
#define APP_CFG_EVAL_STAND_HIP_NORM_MAX    (2.60f) /* 单位: 无量纲；[需用验证集标定] 站立姿态髋点归一化高度上限 */

/* 深蹲（正面机位）。
 * 2026-11-23 放宽：2D 单目 + QVGA 下几何量本身有 10~20% 误差，原阈值只有"标准示范
 * 动作"才不触发，导致用户一动就被扣分。这里只保留"明显错误"才报警。 */
#define APP_CFG_EVAL_SQUAT_READY_TRUNK_MAX_DEG  (15.0f) /* [仅评分/提示用] 已不再作为相位迁移门槛 */
#define APP_CFG_EVAL_SQUAT_VALGUS_RATIO         (0.28f) /* 膝偏移 / 髋宽 上限（原 0.18 太敏感） */
#define APP_CFG_EVAL_SQUAT_RANGE_SHORT_MIN_DEG  (115.0f)/* 没降到 BOTTOM 门槛(<115)就站回去 → 判幅度不足
                                                  * 注意：与 APP_CFG_SQUAT_KNEE_BOTTOM_MAX_DEG 保持一致，
                                                  * 否则会出现「不计数也不提示」的盲区（俯卧撑曾有过，
                                                  * 见 APP_CFG_EVAL_PUSHUP_RANGE_SHORT_MIN_DEG 的说明）。
                                                  * 唯一消费者是 pose_fsm_squat.c；规则层那条判定已移除。 */
#define APP_CFG_EVAL_SQUAT_TRUNK_LEAN_MAX_DEG   (55.0f) /* 躯干过度前倾（原 45） */
#define APP_CFG_EVAL_SQUAT_ASYMMETRY_MAX_DEG    (25.0f) /* 左右膝角差（原 15） */
/* 俯卧撑（正面或侧向 45 度） */
#define APP_CFG_EVAL_PUSHUP_COLLINEAR_MAX_DEG   (20.0f) /* 躯干共线偏差角上限（原 12） */
/* 2026-11-26: 115 -> 110，与 APP_CFG_PUSHUP_ELBOW_BOTTOM_MAX_DEG (110) 对齐。
 *
 * 原来两个阈值不一致，留下一个 [110, 115) 的判定盲区：
 *   肘角只降到 112° 时 → 不满足 <110 进不了 BOTTOM（不计次），
 *   但 bottom_min=112 也不 >115（不报"幅度不足"）→ 做了个"差不多"的俯卧撑，
 *   既不计数也不给任何提示，用户完全不知道被吃了一次。
 * 对齐到 110 后盲区宽度为 0：没到 110 就站回去，一定会在 FSM 层被判幅度不足。
 * 深蹲本来就是两个 115，无此问题。 */
#define APP_CFG_EVAL_PUSHUP_RANGE_SHORT_MIN_DEG (110.0f)/* 没降到 BOTTOM 门槛(<110)就回顶 → 判下放不足 */
#define APP_CFG_EVAL_PUSHUP_ARM_ABD_MAX_DEG     (85.0f) /* 肩肘连线与躯干夹角上限（原 70） */
#define APP_CFG_EVAL_PUSHUP_ASYMMETRY_MAX_DEG   (25.0f) /* 左右肘角差（原 15） */
/* 平板支撑（侧面优先，静态） */
#define APP_CFG_EVAL_PLANK_COLLINEAR_OK_MAX_DEG (12.0f) /* 合格帧的共线偏差角上限（原 10） */
#define APP_CFG_EVAL_PLANK_HIP_OFFSET_MAX_NORM  (0.18f) /* 髋点归一化偏移上限（原 0.12） */
#define APP_CFG_EVAL_PLANK_NOSE_OFFSET_MAX_NORM (0.45f) /* 低头判定上限（原 0.35） */

/* 评分分项权重（扣分表在 pose_rules.h 中引用这些宏）。
 * 2026-11-23：扣分减半 —— 原来是"命中一次就扣 25 分"，一次小幅膝内扣就把 100 分打到 75，
 * 用户感知过于严苛。现在主错误 12 分、次错误 6 分、丢点 10 分。 */
#define APP_CFG_EVAL_W_RANGE           (40u)  /* 幅度满分 */
#define APP_CFG_EVAL_W_ALIGNMENT       (30u)  /* 对线满分 */
#define APP_CFG_EVAL_W_STABILITY       (30u)  /* 稳定满分 */
#define APP_CFG_EVAL_PENALTY_MAJOR     (12u)  /* 单位: 分；主错误单次扣分（原 25） */
#define APP_CFG_EVAL_PENALTY_MINOR     (6u)   /* 单位: 分；次错误单次扣分（原 12） */
#define APP_CFG_EVAL_PENALTY_KP_LOST   (10u)  /* 单位: 分；关键点丢失扣分（原 30） */

/* ==========================================================================
 * 十一、ESP-DL 模型与资源日志
 * ========================================================================== */
#define APP_CFG_CAMERA_SNAPSHOT_BYTES (320u * 240u * 2u) /* 单位: byte；[初值待标定] 帧快照上限 */
#define APP_CFG_MODEL_INPUT_PX       (160u)   /* 单位: px；[模型规格] YOLO11n-Pose 输入 160x160 */
#define APP_CFG_MODEL_PARTITION_SIZE (0x400000u) /* 单位: byte；[分区表] model 分区 4 MB */
#define APP_CFG_MODEL_FILE_BYTES     (3128144u)  /* 单位: byte；[实测] .espdl 文件大小 */
/* 归一化（0~255 域）。ESP-PPQ 导出的 YOLO11 系列常用 0/255；
 * 实机应使用模型 FlatBuffers 元数据核对，可用 pose_model_set_norm() 运行时覆盖。 */
#define APP_CFG_MODEL_MEAN_R         (0.0f)
#define APP_CFG_MODEL_MEAN_G         (0.0f)
#define APP_CFG_MODEL_MEAN_B         (0.0f)
#define APP_CFG_MODEL_STD_R          (255.0f)
#define APP_CFG_MODEL_STD_G          (255.0f)
#define APP_CFG_MODEL_STD_B          (255.0f)
#define APP_CFG_USAGE_LOG_PERIOD_MS  (10000u) /* 单位: ms；资源占用检测周期（默认静默） */
#define APP_CFG_USAGE_LOG_DELTA_KB   (8u)     /* 单位: KB；空闲内存下降超过此值或刷新历史最低才打印 */
/* 启动时自动 dump OV3660 的 79 个 ISP 寄存器会刷几十行日志。
 * 默认关闭自动 dump；主界面的 "ISP" 按钮仍可按需手动触发。改 1 恢复自动。 */
#define APP_CFG_ISP_DUMP_AUTO        (0u)

/* ==========================================================================
 * 摄像头快照 PPA 硬件加速
 * ========================================================================== */
/* 1=用 PPA SRM 硬件做快照的水平镜像 + RGB565 字节序转换（替代软件逐像素），
 * 失败自动回退软件；0=始终走软件逐像素。只影响 source_buf 快照（模型/UI 取帧），
 * 不影响主屏预览。 */
#define APP_CFG_CAMERA_PPA_ENABLE    (1u)

#endif /* APP_CONFIG_H */
