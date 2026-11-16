/*
 * 页面 B · 训练中（第 1 段新增）
 * 骨架画布用已确认存在的 LVGL 9.5 API：lv_canvas_create / set_buffer /
 * fill_bg / set_px；线段与圆点由 ui_workout.c 用 Bresenham 自绘，
 * 不依赖未经工程验证的 draw-descriptor API。
 */
#include "../ui.h"
#include "../ui_strings.h"
#include "../ui_workout.h"
#include "app_config.h"
#include "esp_heap_caps.h"

lv_obj_t * ui_Screen_Workout_Running = NULL;
lv_obj_t * ui_Running_Canvas = NULL;
lv_obj_t * ui_Running_Mode_Value = NULL;
lv_obj_t * ui_Running_Phase_Value = NULL;
lv_obj_t * ui_Running_Reps_Value = NULL;
lv_obj_t * ui_Running_Score_Value = NULL;
lv_obj_t * ui_Running_Score_Range = NULL;
lv_obj_t * ui_Running_Score_Align = NULL;
lv_obj_t * ui_Running_Score_Stable = NULL;
lv_obj_t * ui_Running_Time_Value = NULL;
lv_obj_t * ui_Running_Hold_Value = NULL;
lv_obj_t * ui_Running_Pass_Value = NULL;
lv_obj_t * ui_Running_Error_Label = NULL;
lv_obj_t * ui_Running_Status_Label = NULL;
lv_obj_t * ui_Running_Btn_Pause = NULL;
lv_obj_t * ui_Running_Btn_End = NULL;

/* 画布缓冲只申请一次，训练期间复用，不重复拷贝图像。
 * stride 由 LVGL 计算（可能大于 w*2），视频直接写缓冲时必须按它换行。 */
static uint8_t *s_canvas_buf = NULL;
static uint32_t s_canvas_stride = 0u;

uint8_t *ui_Screen_Workout_Running_get_canvas_buf(void)
{
    return s_canvas_buf;
}

uint32_t ui_Screen_Workout_Running_get_canvas_stride(void)
{
    return s_canvas_stride;
}

void ui_event_Screen_Workout_Running(lv_event_t * e)
{
    (void)e;
}

static void on_pause(lv_event_t * e)
{
    (void)e;
    ui_workout_dispatch(EVT_CMD_PAUSE, 0);
}

static void on_end(lv_event_t * e)
{
    (void)e;
    ui_workout_dispatch(EVT_CMD_END, 0);
}

/* 信息区一行「名称 + 数值」：名称弱化、数值用强调色，步长统一。 */
static lv_obj_t *add_info_row(lv_obj_t *parent, const char *name, const char *init,
                              int32_t *y)
{
    lv_obj_t *key = ui_workout_make_label(parent, name, 452, *y, 140, 24);
    lv_obj_set_style_text_color(key, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
    lv_obj_t *val = ui_workout_make_label(parent, init, 592, *y, 180, 24);
    lv_obj_set_style_text_color(val, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    *y += 26;
    return val;
}

void ui_Screen_Workout_Running_screen_init(void)
{
    if (ui_Screen_Workout_Running != NULL) {
        return;
    }
    ui_Screen_Workout_Running = lv_obj_create(NULL);
    ui_workout_skin_screen(ui_Screen_Workout_Running);
    lv_obj_add_event_cb(ui_Screen_Workout_Running, ui_event_Screen_Workout_Running, LV_EVENT_ALL, NULL);

    /* 顶部状态条（咖啡机 header 的深色条）：模型 / 帧率 / 内存 / 语音。 */
    lv_obj_t *status_bar = ui_workout_make_panel(ui_Screen_Workout_Running, 20, 8, 760, 40);
    lv_obj_set_style_bg_color(status_bar, lv_color_hex(APP_CFG_UI_SKIN_HEADER), 0);
    ui_Running_Status_Label = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_MODEL_MOCK,
                                                    36, 14, 720, 28);
    lv_obj_set_style_text_color(ui_Running_Status_Label,
                                lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);

    /* 骨架画布 + 圆角托底卡片：400x300 保持 QVGA 4:3。 */
    (void)ui_workout_make_panel(ui_Screen_Workout_Running, 14, 84, 412, 312);
    ui_Running_Canvas = lv_canvas_create(ui_Screen_Workout_Running);
    lv_obj_set_pos(ui_Running_Canvas, APP_CFG_UI_CANVAS_X_PX, APP_CFG_UI_CANVAS_Y_PX);
    lv_obj_set_size(ui_Running_Canvas, APP_CFG_UI_CANVAS_W_PX, APP_CFG_UI_CANVAS_H_PX);
    s_canvas_stride = lv_draw_buf_width_to_stride(APP_CFG_UI_CANVAS_W_PX, LV_COLOR_FORMAT_RGB565);
    const size_t buf_bytes = (size_t)s_canvas_stride * APP_CFG_UI_CANVAS_H_PX;
    s_canvas_buf = (uint8_t *)heap_caps_malloc(buf_bytes, MALLOC_CAP_SPIRAM);
    if (s_canvas_buf != NULL) {
        lv_canvas_set_buffer(ui_Running_Canvas, s_canvas_buf,
                             APP_CFG_UI_CANVAS_W_PX, APP_CFG_UI_CANVAS_H_PX,
                             LV_COLOR_FORMAT_RGB565);
        lv_canvas_fill_bg(ui_Running_Canvas, lv_color_hex(APP_CFG_UI_COLOR_BG), LV_OPA_COVER);
    }

    /* 右侧信息卡片：字段值由 ui_workout.c 的 diff 逻辑按需更新。 */
    (void)ui_workout_make_panel(ui_Screen_Workout_Running, 432, 84, 348, 306);
    ui_workout_make_title(ui_Screen_Workout_Running, UI_STR_RUN_TITLE, 452, 90, 300, 36);
    int32_t iy = 128;
    ui_Running_Mode_Value   = add_info_row(ui_Screen_Workout_Running, UI_STR_MODE_LABEL,
                                           UI_STR_SQUAT, &iy);
    ui_Running_Phase_Value  = add_info_row(ui_Screen_Workout_Running, UI_STR_PHASE_LABEL,
                                           UI_STR_PHASE_READY, &iy);
    ui_Running_Reps_Value   = add_info_row(ui_Screen_Workout_Running, UI_STR_REPS_LABEL,
                                           UI_STR_FMT_INT, &iy);
    ui_Running_Score_Value  = add_info_row(ui_Screen_Workout_Running, UI_STR_SCORE_LABEL,
                                           UI_STR_FMT_SCORE, &iy);
    ui_Running_Score_Range  = add_info_row(ui_Screen_Workout_Running, UI_STR_SCORE_RANGE,
                                           UI_STR_FMT_SCORE, &iy);
    ui_Running_Score_Align  = add_info_row(ui_Screen_Workout_Running, UI_STR_SCORE_ALIGN,
                                           UI_STR_FMT_SCORE, &iy);
    ui_Running_Score_Stable = add_info_row(ui_Screen_Workout_Running, UI_STR_SCORE_STABLE,
                                           UI_STR_FMT_SCORE, &iy);
    ui_Running_Time_Value   = add_info_row(ui_Screen_Workout_Running, UI_STR_TIME_LABEL,
                                           UI_STR_FMT_TIME, &iy);
    ui_Running_Hold_Value   = add_info_row(ui_Screen_Workout_Running, UI_STR_HOLD_LABEL,
                                           UI_STR_FMT_MS, &iy);
    ui_Running_Pass_Value   = add_info_row(ui_Screen_Workout_Running, UI_STR_PASS_LABEL,
                                           UI_STR_FMT_PERCENT, &iy);

    /* 错误提示条：同屏最多 1 条，由 ui_workout.c 按优先级选一条。 */
    lv_obj_t *warn = ui_workout_make_panel(ui_Screen_Workout_Running, 20, 404, 500, 48);
    lv_obj_set_style_border_color(warn, lv_color_hex(APP_CFG_UI_SKIN_WARN), 0);
    lv_obj_set_style_bg_color(warn, lv_color_hex(APP_CFG_UI_SKIN_PANEL_DARK), 0);
    ui_Running_Error_Label = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_NO_ERROR,
                                                   36, 414, 470, 28);

    ui_Running_Btn_Pause = ui_workout_make_button(ui_Screen_Workout_Running, UI_STR_BTN_PAUSE,
                                                  540, 404, 110, 52, on_pause);
    ui_Running_Btn_End = ui_workout_make_cta(ui_Screen_Workout_Running, UI_STR_BTN_END,
                                             670, 404, 110, 52, on_end);
    lv_obj_set_style_bg_color(ui_Running_Btn_End, lv_color_hex(APP_CFG_UI_SKIN_WARN), 0);
    lv_obj_set_style_border_color(ui_Running_Btn_End, lv_color_hex(APP_CFG_UI_SKIN_WARN), 0);
}

void ui_Screen_Workout_Running_screen_destroy(void)
{
    if (ui_Screen_Workout_Running != NULL) {
        lv_obj_del(ui_Screen_Workout_Running);
    }
    if (s_canvas_buf != NULL) {
        heap_caps_free(s_canvas_buf);
        s_canvas_buf = NULL;
    }
    s_canvas_stride = 0u;
    ui_Screen_Workout_Running = NULL;
    ui_Running_Canvas = NULL;
    ui_Running_Mode_Value = NULL;
    ui_Running_Phase_Value = NULL;
    ui_Running_Reps_Value = NULL;
    ui_Running_Score_Value = NULL;
    ui_Running_Score_Range = NULL;
    ui_Running_Score_Align = NULL;
    ui_Running_Score_Stable = NULL;
    ui_Running_Time_Value = NULL;
    ui_Running_Hold_Value = NULL;
    ui_Running_Pass_Value = NULL;
    ui_Running_Error_Label = NULL;
    ui_Running_Status_Label = NULL;
    ui_Running_Btn_Pause = NULL;
    ui_Running_Btn_End = NULL;
}
