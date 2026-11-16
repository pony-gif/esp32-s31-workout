/*
 * ui_workout.h —— 健身三页的运行时（第 1 段）
 *
 * 职责（本段唯一的业务协调层，三个页面 .c 只负责建控件）：
 *   1. 创建 app_events 事件总线；
 *   2. 启动 mock 任务，周期性投递 EVT_FRAME_READY / EVT_REP_COUNTED 等事件；
 *   3. 在 ui_task（esp_lvgl_adapter 的 LVGL 线程）里用 lv_timer 驱动事件泵
 *      与「变化触发局部刷新」；所有 lv_* 调用都发生在这个线程；
 *   4. 触摸按钮与 4 个 ADC 按键统一走 ui_workout_dispatch()，不写两套分支；
 *   5. 汇总 eval_result_t 得到结果页数据。
 *
 * 【第 2 段的替换点】
 *   第 2 段只需把 mock 任务换成真实评估数据源，投递同样类型的事件即可，
 *   **不得修改页面代码、不得修改 ui_state_t 的 diff 逻辑**。
 *   UI 从不直接调用任何评估函数，只经 app_events 订阅。
 *
 * 【事件负载约定（不改契约层任何字段名）】
 *   app_event_t.frame 为 void*，按 type 区分：
 *     EVT_FRAME_READY                        -> pose_frame_t*（骨架）
 *     EVT_REP_COUNTED / EVT_ERROR_DETECTED
 *     / EVT_POSTURE_WARN / EVT_SET_COMPLETE -> eval_result_t*（分数/阶段/错误）
 *   app_event_t.value 承载标量（模式、阶段、错误码等）。
 */
#ifndef UI_WORKOUT_H
#define UI_WORKOUT_H

#include <stdint.h>
#include "lvgl.h"
#include "app_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 上一次渲染值缓存：逐字段 diff 后才调用 LVGL API。 */
typedef struct {
    uint32_t frame_id;          /* 最近一次已绘制的帧号 */
    int32_t  mode;              /* workout_mode_t */
    int32_t  phase;             /* pose_phase_t */
    uint32_t rep_count;
    uint32_t hold_ms;
    float    pass_ratio;
    pose_error_t error_mask;
    uint8_t  score_range;
    uint8_t  score_alignment;
    uint8_t  score_stability;
    uint8_t  score_overall;
    uint8_t  low_confidence;
    uint8_t  reserved[3];
    int16_t  kp_x[APP_KP_COUNT]; /* 量化到画布像素坐标，用于判定骨架是否变化 */
    int16_t  kp_y[APP_KP_COUNT];
    uint8_t  kp_valid[APP_KP_COUNT];
} ui_state_t;

/* 结果页汇总（UI 内部结构体，不写入契约层）。 */
typedef struct {
    uint32_t total_reps;
    uint32_t sample_count;
    uint32_t sum_overall;
    uint32_t sum_range;
    uint32_t sum_alignment;
    uint32_t sum_stability;
    uint32_t err_count[9];      /* 与 pose_error_t 的 9 个错误位一一对应 */
    uint32_t plank_pass_sum;    /* 合格率累计，用于求平均 */
    uint32_t plank_sample_count;
    uint32_t plank_best_hold_ms;
} ui_workout_result_t;

/* 在 ui_task 中调用：创建事件总线、mock 任务、lv_timer。 */
void ui_workout_init(void);

/* 在 ui_task 中调用：停止定时器与任务、销毁事件总线。 */
void ui_workout_deinit(void);

/*
 * 统一输入入口。触摸按钮与 ADC 按键都把动作转成 sys_event_t 后调用本函数，
 * 由本函数决定页面切换与事件投递，避免两套业务分支。
 */
void ui_workout_dispatch(sys_event_t evt, int32_t value);

/*
 * ADC 按键转发入口。main.c 的 factory_button_event_cb 已统一注册按键，
 * 本函数不重复创建按钮，只接收「按键序号 + 事件码」并转成 sys_event_t。
 * button_event 用整数传递，避免 ui 层反向依赖 iot_button.h。
 */
void ui_workout_on_hw_button(int button_index, int button_event);

/* 页面切换（追加到 ui/ui.h 导出）。 */
void ui_workout_show_select(void);
void ui_workout_show_running(void);
void ui_workout_show_result(void);

/* 页面 A 的身高加减与选中态刷新（由按钮回调在 ui_task 内调用）。 */
void ui_workout_adjust_height(int32_t delta_cm);
void ui_workout_refresh_select(void);

/* 供第 2 段读取：用户在页面 A 设定的站立身高（cm），用于像素尺度标定。 */
uint32_t ui_workout_get_height_cm(void);
int32_t ui_workout_get_mode(void);

/* 三个页面共用的建控件辅助（实现在 ui_workout.c，避免重复代码）。
 * 统一使用 LVGL 内置 montserrat 字体，深色卡片 + 橙色 CTA，无外部资源依赖。 */
lv_obj_t *ui_workout_make_label(lv_obj_t *parent, const char *text,
                                int32_t x, int32_t y, int32_t w, int32_t h);
lv_obj_t *ui_workout_make_title(lv_obj_t *parent, const char *text,
                                int32_t x, int32_t y, int32_t w, int32_t h);
lv_obj_t *ui_workout_make_button(lv_obj_t *parent, const char *text,
                                 int32_t x, int32_t y, int32_t w, int32_t h,
                                 lv_event_cb_t cb);
lv_obj_t *ui_workout_make_cta(lv_obj_t *parent, const char *text,
                              int32_t x, int32_t y, int32_t w, int32_t h,
                              lv_event_cb_t cb);
lv_obj_t *ui_workout_make_panel(lv_obj_t *parent, int32_t x, int32_t y,
                                int32_t w, int32_t h);
/* 页面底色 + 原生渐变；须在创建任何子控件前调用。 */
void ui_workout_skin_screen(lv_obj_t *screen);

/* 缓存最新骨架帧（只在 ui_task 内调用）。真正的绘制由定时器把摄像头视频
 * 与骨架合成到页面 B 的画布框里，保证 17 个点叠在同一帧画面上。 */
void ui_workout_render_frame(const pose_frame_t *frame);
void ui_workout_render_eval(const eval_result_t *result);

#ifdef __cplusplus
}
#endif

#endif /* UI_WORKOUT_H */
