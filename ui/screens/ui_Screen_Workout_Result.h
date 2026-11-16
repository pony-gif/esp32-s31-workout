/* ui_Screen_Workout_Result.h —— 页面 C 训练结果（第 1 段新增，SquareLine 命名风格） */
#ifndef _UI_SCREEN_WORKOUT_RESULT_H
#define _UI_SCREEN_WORKOUT_RESULT_H

#include "../ui.h"

#ifdef __cplusplus
extern "C" {
#endif

extern lv_obj_t * ui_Screen_Workout_Result;
extern lv_obj_t * ui_Result_Total_Value;
extern lv_obj_t * ui_Result_Avg_Value;
extern lv_obj_t * ui_Result_Avg_Range;
extern lv_obj_t * ui_Result_Avg_Align;
extern lv_obj_t * ui_Result_Avg_Stable;
extern lv_obj_t * ui_Result_Errors_Value;
extern lv_obj_t * ui_Result_Plank_Pass;
extern lv_obj_t * ui_Result_Plank_Best;
extern lv_obj_t * ui_Result_Btn_Again;
extern lv_obj_t * ui_Result_Btn_Back;

void ui_event_Screen_Workout_Result(lv_event_t * e);
void ui_Screen_Workout_Result_screen_init(void);
void ui_Screen_Workout_Result_screen_destroy(void);

#ifdef __cplusplus
}
#endif

#endif /* _UI_SCREEN_WORKOUT_RESULT_H */
