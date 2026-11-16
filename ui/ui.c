/*
 * ui.c —— 健身 UI 初始化（已彻底移除咖啡机页面）
 *
 * 只创建三个健身页面并启动 workout 运行时；上电/复位默认页由
 * app_main 在 LVGL 锁内调用 ui_workout_show_select() 指定。
 */
#include "ui.h"
#include "ui_workout.h"

void ui_init(void)
{
    lv_disp_t *dispp = lv_display_get_default();
    lv_theme_t *theme = lv_theme_simple_init(dispp);
    lv_disp_set_theme(dispp, theme);

    ui_Screen_Workout_Select_screen_init();
    ui_Screen_Workout_Running_screen_init();
    ui_Screen_Workout_Result_screen_init();
    ui_workout_init();
}

void ui_destroy(void)
{
    ui_workout_deinit();
    ui_Screen_Workout_Select_screen_destroy();
    ui_Screen_Workout_Running_screen_destroy();
    ui_Screen_Workout_Result_screen_destroy();
}
