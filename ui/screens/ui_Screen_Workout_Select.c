/*
 * 页面 A · 动作选择（第 1 段新增）
 * 风格沿用 SquareLine：全局 lv_obj_t* + *_screen_init / *_screen_destroy。
 * 本文件只创建控件；所有事件统一转成 sys_event_t 交给 ui_workout_dispatch()，
 * 输入语义只有一套，触摸与 ADC 按键共用。
 */
#include "../ui.h"
#include "../ui_strings.h"
#include "../ui_workout.h"
#include "app_config.h"

lv_obj_t * ui_Screen_Workout_Select = NULL;
lv_obj_t * ui_Select_Card_Squat = NULL;
lv_obj_t * ui_Select_Card_Pushup = NULL;
lv_obj_t * ui_Select_Card_Plank = NULL;
lv_obj_t * ui_Select_Card_Mark = NULL;
lv_obj_t * ui_Select_Height_Value = NULL;
lv_obj_t * ui_Select_Btn_Height_Dec = NULL;
lv_obj_t * ui_Select_Btn_Height_Inc = NULL;
lv_obj_t * ui_Select_Btn_Start = NULL;

void ui_event_Screen_Workout_Select(lv_event_t * e)
{
    (void)e;
    /* 屏幕级事件暂不处理，保留 SquareLine 生成的入口形态。 */
}

static void on_card_squat(lv_event_t * e)
{
    (void)e;
    ui_workout_dispatch(EVT_MODE_CHANGED, WORKOUT_SQUAT);
}

static void on_card_pushup(lv_event_t * e)
{
    (void)e;
    ui_workout_dispatch(EVT_MODE_CHANGED, WORKOUT_PUSHUP);
}

static void on_card_plank(lv_event_t * e)
{
    (void)e;
    ui_workout_dispatch(EVT_MODE_CHANGED, WORKOUT_PLANK);
}

static void on_height_dec(lv_event_t * e)
{
    (void)e;
    ui_workout_adjust_height(-(int32_t)APP_CFG_UI_HEIGHT_STEP_CM);
}

static void on_height_inc(lv_event_t * e)
{
    (void)e;
    ui_workout_adjust_height((int32_t)APP_CFG_UI_HEIGHT_STEP_CM);
}

static void on_start(lv_event_t * e)
{
    (void)e;
    /* 先确认模式，再开始训练；两个事件都走同一条分发链。 */
    ui_workout_dispatch(EVT_MODE_CHANGED, (int32_t)ui_workout_get_mode());
    ui_workout_dispatch(EVT_CMD_START, 0);
}

/* 机位提示：弱化色小字，统一排在底部提示面板里（20px 中文，行高 26）。 */
static void add_hint_row(lv_obj_t *parent, const char *text, int32_t y)
{
    lv_obj_t *lab = ui_workout_make_label(parent, text, 60, y, 400, 26);
    lv_obj_set_style_text_color(lab, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
}

/* 动作卡片文字用 CJK 16px（中文“深蹲/俯卧撑/平板支撑”），选中态由 ui_workout_refresh_select() 上色。 */
static void enlarge_card_text(lv_obj_t *card)
{
    lv_obj_t *lab = (card != NULL) ? lv_obj_get_child(card, 0) : NULL;
    if (lab != NULL) {
        lv_obj_set_style_text_font(lab, &ui_font_cjk20, 0);
    }
}

void ui_Screen_Workout_Select_screen_init(void)
{
    if (ui_Screen_Workout_Select != NULL) {
        return;
    }
    ui_Screen_Workout_Select = lv_obj_create(NULL);
    ui_workout_skin_screen(ui_Screen_Workout_Select);
    lv_obj_add_event_cb(ui_Screen_Workout_Select, ui_event_Screen_Workout_Select, LV_EVENT_ALL, NULL);

    /* 顶栏：深色圆角条 + 橙色竖标 + 中文大标题（沿用咖啡机 header 的层次） */
    lv_obj_t *header = ui_workout_make_panel(ui_Screen_Workout_Select, 24, 16, 752, 60);
    lv_obj_set_style_bg_color(header, lv_color_hex(APP_CFG_UI_SKIN_HEADER), 0);
    lv_obj_t *bar = ui_workout_make_panel(ui_Screen_Workout_Select, 44, 28, 6, 36);
    lv_obj_set_style_bg_color(bar, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 3, 0);
    ui_workout_make_title(ui_Screen_Workout_Select, UI_STR_SELECT_TITLE, 64, 24, 400, 44);

    /* 三个动作卡片 */
    ui_Select_Card_Squat = ui_workout_make_button(ui_Screen_Workout_Select, UI_STR_SQUAT,
                                                  40, 100, 220, 105, on_card_squat);
    ui_Select_Card_Pushup = ui_workout_make_button(ui_Screen_Workout_Select, UI_STR_PUSHUP,
                                                   290, 100, 220, 105, on_card_pushup);
    ui_Select_Card_Plank = ui_workout_make_button(ui_Screen_Workout_Select, UI_STR_PLANK,
                                                  540, 100, 220, 105, on_card_plank);
    enlarge_card_text(ui_Select_Card_Squat);
    enlarge_card_text(ui_Select_Card_Pushup);
    enlarge_card_text(ui_Select_Card_Plank);

    ui_Select_Card_Mark = ui_workout_make_label(ui_Screen_Workout_Select, UI_STR_SELECTED_MARK,
                                                40, 212, 300, 28);
    lv_obj_set_style_text_color(ui_Select_Card_Mark, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);

    /* 身高卡片 */
    (void)ui_workout_make_panel(ui_Screen_Workout_Select, 40, 246, 360, 100);
    ui_workout_make_label(ui_Screen_Workout_Select, UI_STR_HEIGHT_LABEL, 60, 254, 220, 30);
    ui_Select_Btn_Height_Dec = ui_workout_make_button(ui_Screen_Workout_Select, UI_STR_HEIGHT_DEC,
                                                      60, 290, 60, 46, on_height_dec);
    ui_Select_Height_Value = ui_workout_make_label(ui_Screen_Workout_Select, UI_STR_FMT_CM,
                                                   130, 290, 150, 46);
    /* 数值用 Montserrat 24px（CJK 字体固定 20px，数字会偏小），在 46px 高的行里垂直居中（y 300）。 */
    if (ui_Select_Height_Value != NULL) {
        lv_obj_set_style_text_font(ui_Select_Height_Value, &lv_font_montserrat_24, 0);
        lv_obj_set_y(ui_Select_Height_Value, 300);
    }
    ui_Select_Btn_Height_Inc = ui_workout_make_button(ui_Screen_Workout_Select, UI_STR_HEIGHT_INC,
                                                      290, 290, 60, 46, on_height_inc);

    /* 机位提示卡片（4 行 × 26px 行高） */
    (void)ui_workout_make_panel(ui_Screen_Workout_Select, 40, 360, 440, 118);
    add_hint_row(ui_Screen_Workout_Select, UI_STR_CAMERA_HINT_1, 366);
    add_hint_row(ui_Screen_Workout_Select, UI_STR_CAMERA_HINT_2, 392);
    add_hint_row(ui_Screen_Workout_Select, UI_STR_CAMERA_HINT_3, 418);
    add_hint_row(ui_Screen_Workout_Select, UI_STR_CAMERA_HINT_4, 444);

    /* 主 CTA：咖啡机式橙色大圆角按钮 */
    ui_Select_Btn_Start = ui_workout_make_cta(ui_Screen_Workout_Select, UI_STR_BTN_START,
                                              540, 380, 220, 64, on_start);

    ui_workout_refresh_select();
}

void ui_Screen_Workout_Select_screen_destroy(void)
{
    if (ui_Screen_Workout_Select != NULL) {
        lv_obj_del(ui_Screen_Workout_Select);
    }
    ui_Screen_Workout_Select = NULL;
    ui_Select_Card_Squat = NULL;
    ui_Select_Card_Pushup = NULL;
    ui_Select_Card_Plank = NULL;
    ui_Select_Card_Mark = NULL;
    ui_Select_Height_Value = NULL;
    ui_Select_Btn_Height_Dec = NULL;
    ui_Select_Btn_Height_Inc = NULL;
    ui_Select_Btn_Start = NULL;
}
