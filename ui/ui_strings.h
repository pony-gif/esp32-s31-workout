/*
 * ui_strings.h —— UI 全部可见文案的唯一出处
 *
 * 2026-11-23：文案全部改为**中文**。工程原先只有 Montserrat ASCII 字库，中文会显示成方框；
 * 现在启用 LVGL 自带的 SourceHanSansSC 16px CJK 字体（sdkconfig：
 * CONFIG_LV_FONT_SOURCE_HAN_SANS_SC_16_CJK=y），中文标签统一用
 * lv_font_source_han_sans_sc_16_cjk；数字/单位仍用 Montserrat（46/24/18/14）保证观感。
 * 格式串（%u / %.1f）里的单位刻意保留 ASCII（s / cm / KB）——它们走 Montserrat 渲染。
 */
#ifndef UI_STRINGS_H
#define UI_STRINGS_H

/* 页面 A · 动作选择（大标题保留英文，用 Montserrat 32px 更醒目） */
#define UI_STR_SELECT_TITLE       "workout"
#define UI_STR_SQUAT              "深蹲"
#define UI_STR_PUSHUP             "俯卧撑"
#define UI_STR_PLANK              "平板支撑"
#define UI_STR_HEIGHT_LABEL       "身高"
#define UI_STR_HEIGHT_DEC         "-"
#define UI_STR_HEIGHT_INC         "+"
#define UI_STR_CAMERA_HINT_1      "正对镜头 全身入画"
#define UI_STR_CAMERA_HINT_2      "镜头高度 胸口到腰部"
#define UI_STR_CAMERA_HINT_3      "俯卧撑可侧向 45 度"
#define UI_STR_CAMERA_HINT_4      "分数低?调整站姿后重试"
#define UI_STR_BTN_START          "开始"
#define UI_STR_SELECTED_MARK      "已选择"

/* 页面 B · 训练中 */
#define UI_STR_RUN_TITLE          "训练中"
#define UI_STR_MODE_LABEL         "动作"
#define UI_STR_PHASE_LABEL        "相位"
#define UI_STR_REPS_LABEL         "次数"
#define UI_STR_SCORE_LABEL        "得分"
#define UI_STR_SCORE_RANGE        "幅度"
#define UI_STR_SCORE_ALIGN        "对线"
#define UI_STR_SCORE_STABLE       "稳定"
/* 训练页左列：按当前动作显示关键关节角度（取代原来的幅度/对线/稳定） */
#define UI_STR_ANG_KNEE           "膝角"
#define UI_STR_ANG_LKNEE          "左膝"
#define UI_STR_ANG_RKNEE          "右膝"
#define UI_STR_ANG_ELBOW          "肘角"
#define UI_STR_ANG_LELBOW         "左肘"
#define UI_STR_ANG_RELBOW         "右肘"
#define UI_STR_ANG_COLLINEAR      "共线"
#define UI_STR_ANG_HIPOFF         "髋偏"
#define UI_STR_ANG_TRUNK          "躯干"
#define UI_STR_TIME_LABEL         "时间"
#define UI_STR_HOLD_LABEL         "保持"
#define UI_STR_PASS_LABEL         "达标"
#define UI_STR_STATUS_LABEL       "状态"
#define UI_STR_FPS_LABEL          "帧率"
#define UI_STR_PSRAM_LABEL        "内存"
#define UI_STR_VOICE_LABEL        "语音"
/* 画布顶层提示与倒计时 */
#define UI_STR_TAP_TO_START       "点击开始"
#define UI_STR_BTN_PAUSE          "暂停"
#define UI_STR_BTN_END            "结束"
#define UI_STR_COUNTDOWN          "%u 秒后开始"
#define UI_STR_VOICE_MOCK         "语音：模拟"
/* 顶部系统状态单行标签：帧率（画面）、骨架、置信度 */
#define UI_STR_SYS_FPS            "帧率"
#define UI_STR_SYS_POSE           "骨架"
#define UI_STR_SYS_PERSON         "置信"
#define UI_STR_NO_ERROR           "正常"
#define UI_STR_LOW_CONF           "置信度低"

/* 阶段文字（pose_phase_t 映射） */
#define UI_STR_PHASE_READY        "准备"
#define UI_STR_PHASE_DESCEND      "下放"
#define UI_STR_PHASE_BOTTOM       "底部"
#define UI_STR_PHASE_ASCEND       "上起"
#define UI_STR_PHASE_COMPLETE     "完成"
#define UI_STR_PHASE_HOLD         "保持"

/* 错误提示（pose_error_t 位掩码映射；顺序即优先级从高到低） */
#define UI_STR_ERR_KEYPOINT_LOST  "关键点丢失"
#define UI_STR_ERR_CAMERA_OFFSET  "机位偏移"
#define UI_STR_ERR_KNEE_VALGUS    "注意膝盖"
#define UI_STR_ERR_SAG            "塌腰"
#define UI_STR_ERR_HIP_RAISE      "撅臀"
#define UI_STR_ERR_TRUNK_LEAN     "躯干前倾"
#define UI_STR_ERR_RANGE_SHORT    "幅度不足"
#define UI_STR_ERR_ASYMMETRY      "左右不对称"
#define UI_STR_ERR_ARM_ABDUCTION  "手臂外展过大"

/* 俯卧撑/平板的方向提示文案。选哪一个由 ui_workout.c 依据
 * APP_CFG_POSE_ROT90_CLOCKWISE 决定（顺时针=头朝左，逆时针=头朝右）。 */
#define UI_STR_DIR_HEAD_LEFT      ">>头向右侧卧>>"
#define UI_STR_DIR_HEAD_RIGHT     "<<头向左侧卧<<"

/* 页面 C · 训练结果（大标题保留英文） */
#define UI_STR_RESULT_TITLE       "result"
#define UI_STR_RESULT_TOTAL       "总次数"
#define UI_STR_RESULT_AVG         "平均分"
#define UI_STR_RESULT_AVG_RANGE   "平均幅度"
#define UI_STR_RESULT_AVG_ALIGN   "平均对线"
#define UI_STR_RESULT_AVG_STABLE  "平均稳定"
#define UI_STR_RESULT_ERRORS      "错误次数"
#define UI_STR_RESULT_PLANK_PASS  "平板达标"
#define UI_STR_RESULT_PLANK_BEST  "最长保持"
#define UI_STR_BTN_AGAIN          "再来一组"
#define UI_STR_BTN_BACK           "返回"

/* 数字/单位格式串也集中在此；单位保留 ASCII（走 Montserrat） */
#define UI_STR_FMT_INT            "%u"
#define UI_STR_FMT_CM             "%u cm"
#define UI_STR_FMT_SCORE          "%u"
#define UI_STR_FMT_PAIR           "%s %u"
#define UI_STR_FMT_TIME           "%u s"
#define UI_STR_FMT_PERCENT        "%u%%"
/* 训练页主卡：本次 rep 用时（成熟健身 App 的 tempo 指标） */
#define UI_STR_TEMPO_LABEL        "节奏"
#define UI_STR_FMT_MS             "%.1f s"
/* 角度显示（训练页左列三格） */
#define UI_STR_FMT_DEG            "%.0f°"
#define UI_STR_FMT_KB             "%u kb"
#define UI_STR_FMT_FPS            "%u fps"
/* 状态栏 7 个参数：模型, 状态标签, 内存标签, 内存值, 帧率标签, 帧数值, 唤醒状态 */
#define UI_STR_FMT_STATUS         "%s | %s %s %u kb | %s %u | %s"
/* 实时状态栏 8 个参数：模型状态, psram 标签, psram 值, fps 标签, fps 值,
 * 检测分数整数, 检测分数小数, 有效关键点数。model: espdl 即模型在跑。
 * 右侧窄栏两行显示：第一行模型+内存，第二行帧率+检测。 */
#define UI_STR_FMT_STATUS_LIVE    "%s | %s %u kb\n%s %u | person %u.%02u kp %u"

#endif /* UI_STRINGS_H */
