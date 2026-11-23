/*
 * ui_strings.h —— UI 全部可见文案的唯一出处
 *
 * 文案统一为英文小写，使用工程原有的 Lato ASCII 字库
 * （LVGL 内置 lv_font_montserrat_24 / lv_font_montserrat_32），
 * 不需要任何 SquareLine 字库或中文字库。格式串里的 %u / %s 与调用点参数顺序保持一致。
 */
#ifndef UI_STRINGS_H
#define UI_STRINGS_H

/* 页面 A · 动作选择 */
#define UI_STR_SELECT_TITLE       "workout"
#define UI_STR_SQUAT              "squat"
#define UI_STR_PUSHUP             "pushup"
#define UI_STR_PLANK              "plank"
#define UI_STR_HEIGHT_LABEL       "height"
#define UI_STR_HEIGHT_DEC         "-"
#define UI_STR_HEIGHT_INC         "+"
#define UI_STR_CAMERA_HINT_1      "face camera, full body in frame"
#define UI_STR_CAMERA_HINT_2      "camera at chest / hip height"
#define UI_STR_CAMERA_HINT_3      "pushup: side 45 deg is ok"
#define UI_STR_CAMERA_HINT_4      "low score? adjust your stance"
#define UI_STR_BTN_START          "start"
#define UI_STR_SELECTED_MARK      "selected"

/* 页面 B · 训练中 */
#define UI_STR_RUN_TITLE          "training"
#define UI_STR_MODE_LABEL         "mode"
#define UI_STR_PHASE_LABEL        "phase"
#define UI_STR_REPS_LABEL         "reps"
#define UI_STR_SCORE_LABEL        "score"
#define UI_STR_SCORE_RANGE        "range"
#define UI_STR_SCORE_ALIGN        "align"
#define UI_STR_SCORE_STABLE       "stable"
#define UI_STR_TIME_LABEL         "time"
#define UI_STR_HOLD_LABEL         "hold"
#define UI_STR_PASS_LABEL         "pass"
#define UI_STR_STATUS_LABEL       "status"
#define UI_STR_FPS_LABEL          "fps"
#define UI_STR_PSRAM_LABEL        "psram"
#define UI_STR_VOICE_LABEL        "voice"
#define UI_STR_BTN_START          "start"
/* 画布顶层提示与倒计时：当前字库仅 ASCII，故用英文显示 */
#define UI_STR_TAP_TO_START       "click start to begin"
#define UI_STR_BTN_PAUSE          "pause"
#define UI_STR_BTN_END            "end"
#define UI_STR_COUNTDOWN          "start in %u s"
#define UI_STR_VOICE_MOCK         "wake: mock"
/* 顶部系统状态单行标签：fps（采集/画面）、pose（骨架）、person */
#define UI_STR_SYS_FPS            "fps"
#define UI_STR_SYS_POSE           "pose"
#define UI_STR_SYS_PERSON         "person"
#define UI_STR_NO_ERROR           "ok"
#define UI_STR_LOW_CONF           "low confidence"

/* 阶段文字（pose_phase_t 映射） */
#define UI_STR_PHASE_READY        "ready"
#define UI_STR_PHASE_DESCEND      "flex"
#define UI_STR_PHASE_BOTTOM       "bottom"
#define UI_STR_PHASE_ASCEND       "extend"
#define UI_STR_PHASE_COMPLETE     "complete"
#define UI_STR_PHASE_HOLD         "hold"

/* 错误提示（pose_error_t 位掩码映射；顺序即优先级从高到低） */
#define UI_STR_ERR_KEYPOINT_LOST  "keypoint lost"
#define UI_STR_ERR_CAMERA_OFFSET  "camera offset"
#define UI_STR_ERR_KNEE_VALGUS    "knee valgus"
#define UI_STR_ERR_SAG            "hip sag"
#define UI_STR_ERR_HIP_RAISE      "hip raised"
#define UI_STR_ERR_TRUNK_LEAN     "trunk lean"
#define UI_STR_ERR_RANGE_SHORT    "range short"
#define UI_STR_ERR_ASYMMETRY      "asymmetry"
#define UI_STR_ERR_ARM_ABDUCTION  "arm too wide"

/* 页面 C · 训练结果 */
#define UI_STR_RESULT_TITLE       "result"
#define UI_STR_RESULT_TOTAL       "total reps"
#define UI_STR_RESULT_AVG         "avg score"
#define UI_STR_RESULT_AVG_RANGE   "avg range"
#define UI_STR_RESULT_AVG_ALIGN   "avg align"
#define UI_STR_RESULT_AVG_STABLE  "avg stable"
#define UI_STR_RESULT_ERRORS      "error counts"
#define UI_STR_RESULT_PLANK_PASS  "plank pass"
#define UI_STR_RESULT_PLANK_BEST  "best hold"
#define UI_STR_BTN_AGAIN          "again"
#define UI_STR_BTN_BACK           "back"

/* 数字/单位格式串也集中在此；参数顺序由调用点决定，改动需同步核对 */
#define UI_STR_FMT_INT            "%u"
#define UI_STR_FMT_CM             "%u cm"
#define UI_STR_FMT_SCORE          "%u"
#define UI_STR_FMT_PAIR           "%s %u"
#define UI_STR_FMT_TIME           "%u s"
#define UI_STR_FMT_PERCENT        "%u%%"
/* 训练页主卡：本次 rep 用时（成熟健身 App 的 tempo 指标）。
 * 注意：本工程的中文字库是"子集字库"，只有已在用的字（如"相位/次数/得分"）。
 * 新增中文（例如"节奏"）不在字库里会显示成方框，所以这里用 ASCII 标签。 */
#define UI_STR_TEMPO_LABEL        "TEMPO"
#define UI_STR_FMT_MS             "%.1f s"
#define UI_STR_FMT_KB             "%u kb"
#define UI_STR_FMT_FPS            "%u fps"
/* 状态栏 7 个参数：模型, 状态标签, 内存标签, 内存值, 帧率标签, 帧数值, 唤醒状态 */
#define UI_STR_FMT_STATUS         "%s | %s %s %u kb | %s %u | %s"
/* 实时状态栏 8 个参数：模型状态, psram 标签, psram 值, fps 标签, fps 值,
 * 检测分数整数, 检测分数小数, 有效关键点数。model: espdl 即模型在跑。
 * 右侧窄栏两行显示：第一行模型+内存，第二行帧率+检测。 */
#define UI_STR_FMT_STATUS_LIVE    "%s | %s %u kb\n%s %u | person %u.%02u kp %u"

#endif /* UI_STRINGS_H */
