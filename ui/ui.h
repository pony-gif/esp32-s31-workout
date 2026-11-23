/*
 * ui.h —— 健身 UI 公共头（咖啡机 SquareLine 页面/资源已完全移除）
 *
 * 只导出三个健身页面与 UI 生命周期；字体统一使用 LVGL 内置
 * lv_font_montserrat_*（sdkconfig 已启用 14/18/24/32/46），
 * 不再依赖任何 SquareLine 生成的字库、图片或组件。
 */
#ifndef UI_H
#define UI_H

#include "lvgl.h"
#include "ui_font_cjk20.h"

#ifdef __cplusplus
extern "C" {
#endif

#include "screens/ui_Screen_Workout_Select.h"
#include "screens/ui_Screen_Workout_Running.h"
#include "screens/ui_Screen_Workout_Result.h"

void ui_init(void);
void ui_destroy(void);

#ifdef __cplusplus
}
#endif

#endif /* UI_H */
