/* ui_Screen_Workout_Select.h —— 页面 A 动作选择（第 1 段新增，SquareLine 命名风格） */
#ifndef _UI_SCREEN_WORKOUT_SELECT_H
#define _UI_SCREEN_WORKOUT_SELECT_H

#include "../ui.h"

#ifdef __cplusplus
extern "C" {
#endif

extern lv_obj_t * ui_Screen_Workout_Select;
extern lv_obj_t * ui_Select_Card_Squat;
extern lv_obj_t * ui_Select_Card_Pushup;
extern lv_obj_t * ui_Select_Card_Plank;
extern lv_obj_t * ui_Select_Card_Mark;
extern lv_obj_t * ui_Select_Height_Value;
extern lv_obj_t * ui_Select_Btn_Height_Dec;
extern lv_obj_t * ui_Select_Btn_Height_Inc;
extern lv_obj_t * ui_Select_Btn_Start;

void ui_event_Screen_Workout_Select(lv_event_t * e);
void ui_Screen_Workout_Select_screen_init(void);
void ui_Screen_Workout_Select_screen_destroy(void);

#ifdef __cplusplus
}
#endif

#endif /* _UI_SCREEN_WORKOUT_SELECT_H */
