/*
 * 页面 C · 训练结果（第 1 段新增）
 * 所有字段从 ui_workout.c 汇总的 eval_result_t 序列得到，字段名与契约一致；
 * 页面本身不调用任何评估函数，也不直接读取事件队列。
 */
#include "../ui.h"
#include "../ui_strings.h"
#include "../ui_workout.h"
#include "app_config.h"

lv_obj_t * ui_Screen_Workout_Result = NULL;
lv_obj_t * ui_Result_Total_Value = NULL;
lv_obj_t * ui_Result_Avg_Value = NULL;
lv_obj_t * ui_Result_Avg_Range = NULL;
lv_obj_t * ui_Result_Avg_Align = NULL;
lv_obj_t * ui_Result_Avg_Stable = NULL;
lv_obj_t * ui_Result_Errors_Value = NULL;
lv_obj_t * ui_Result_Plank_Pass = NULL;
lv_obj_t * ui_Result_Plank_Best = NULL;
lv_obj_t * ui_Result_Btn_Again = NULL;
lv_obj_t * ui_Result_Btn_Back = NULL;

void ui_event_Screen_Workout_Result(lv_event_t * e)
{
    (void)e;
}

static void on_again(lv_event_t * e)
{
    (void)e;
    ui_workout_dispatch(EVT_CMD_REPEAT_DEMO, 0);
}

static void on_back(lv_event_t * e)
{
    (void)e;
    ui_workout_dispatch(EVT_CMD_SWITCH_MODE, 0);
}

/* 结果行：左侧字段名弱化，右侧数值用强调色。 */
static lv_obj_t *add_result_row(lv_obj_t *parent, const char *name, const char *init,
                                int32_t *y)
{
    lv_obj_t *key = ui_workout_make_label(parent, name, 70, *y, 320, 30);
    lv_obj_set_style_text_color(key, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
    lv_obj_t *val = ui_workout_make_label(parent, init, 430, *y, 280, 30);
    /* 数值用 Montserrat 24px 并右对齐，形成「字段名左 / 数值右」的整齐表格。 */
    lv_obj_set_style_text_font(val, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(val, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    *y += 32;
    return val;
}

void ui_Screen_Workout_Result_screen_init(void)
{
    if (ui_Screen_Workout_Result != NULL) {
        return;
    }
    ui_Screen_Workout_Result = lv_obj_create(NULL);
    ui_workout_skin_screen(ui_Screen_Workout_Result);
    lv_obj_add_event_cb(ui_Screen_Workout_Result, ui_event_Screen_Workout_Result, LV_EVENT_ALL, NULL);

    /* 顶栏与选择页一致 */
    lv_obj_t *header = ui_workout_make_panel(ui_Screen_Workout_Result, 24, 16, 752, 60);
    lv_obj_set_style_bg_color(header, lv_color_hex(APP_CFG_UI_SKIN_HEADER), 0);
    lv_obj_t *bar = ui_workout_make_panel(ui_Screen_Workout_Result, 44, 28, 6, 36);
    lv_obj_set_style_bg_color(bar, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 3, 0);
    ui_workout_make_title(ui_Screen_Workout_Result, UI_STR_RESULT_TITLE, 64, 24, 400, 44);

    /* 成绩卡片 */
    (void)ui_workout_make_panel(ui_Screen_Workout_Result, 40, 90, 720, 250);
    int32_t iy = 104;
    ui_Result_Total_Value  = add_result_row(ui_Screen_Workout_Result, UI_STR_RESULT_TOTAL,
                                            UI_STR_FMT_INT, &iy);
    ui_Result_Avg_Value    = add_result_row(ui_Screen_Workout_Result, UI_STR_RESULT_AVG,
                                            UI_STR_FMT_SCORE, &iy);
    ui_Result_Avg_Range    = add_result_row(ui_Screen_Workout_Result, UI_STR_RESULT_AVG_RANGE,
                                            UI_STR_FMT_SCORE, &iy);
    ui_Result_Avg_Align    = add_result_row(ui_Screen_Workout_Result, UI_STR_RESULT_AVG_ALIGN,
                                            UI_STR_FMT_SCORE, &iy);
    ui_Result_Avg_Stable   = add_result_row(ui_Screen_Workout_Result, UI_STR_RESULT_AVG_STABLE,
                                            UI_STR_FMT_SCORE, &iy);
    ui_Result_Plank_Pass   = add_result_row(ui_Screen_Workout_Result, UI_STR_RESULT_PLANK_PASS,
                                            UI_STR_FMT_PERCENT, &iy);
    ui_Result_Plank_Best   = add_result_row(ui_Screen_Workout_Result, UI_STR_RESULT_PLANK_BEST,
                                            "0.0 s", &iy);

    /* 错误统计条 */
    (void)ui_workout_make_panel(ui_Screen_Workout_Result, 40, 352, 720, 64);
    ui_workout_make_label(ui_Screen_Workout_Result, UI_STR_RESULT_ERRORS, 60, 370, 200, 28);
    ui_Result_Errors_Value = ui_workout_make_label(ui_Screen_Workout_Result, UI_STR_FMT_INT,
                                                   270, 370, 470, 28);
    lv_obj_set_style_text_font(ui_Result_Errors_Value, &lv_font_montserrat_24, 0);

    /* 主 CTA + 次要按钮 */
    ui_Result_Btn_Again = ui_workout_make_cta(ui_Screen_Workout_Result, UI_STR_BTN_AGAIN,
                                              200, 424, 200, 52, on_again);
    ui_Result_Btn_Back = ui_workout_make_button(ui_Screen_Workout_Result, UI_STR_BTN_BACK,
                                                420, 424, 180, 52, on_back);
}

void ui_Screen_Workout_Result_screen_destroy(void)
{
    if (ui_Screen_Workout_Result != NULL) {
        lv_obj_del(ui_Screen_Workout_Result);
    }
    ui_Screen_Workout_Result = NULL;
    ui_Result_Total_Value = NULL;
    ui_Result_Avg_Value = NULL;
    ui_Result_Avg_Range = NULL;
    ui_Result_Avg_Align = NULL;
    ui_Result_Avg_Stable = NULL;
    ui_Result_Errors_Value = NULL;
    ui_Result_Plank_Pass = NULL;
    ui_Result_Plank_Best = NULL;
    ui_Result_Btn_Again = NULL;
    ui_Result_Btn_Back = NULL;
}
