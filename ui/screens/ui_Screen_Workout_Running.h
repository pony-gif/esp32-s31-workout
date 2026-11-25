/* ui_Screen_Workout_Running.h —— 页面 B 训练中（第 1 段新增，SquareLine 命名风格） */
#ifndef _UI_SCREEN_WORKOUT_RUNNING_H
#define _UI_SCREEN_WORKOUT_RUNNING_H

#include <stdint.h>
#include "../ui.h"

#ifdef __cplusplus
extern "C" {
#endif

extern lv_obj_t * ui_Screen_Workout_Running;
extern lv_obj_t * ui_Running_Canvas;
extern lv_obj_t * ui_Running_Deco_Frame;   /* 视频装饰框（在画布之前创建，z 序在下） */
extern lv_obj_t * ui_Running_Mode_Value;
extern lv_obj_t * ui_Running_Phase_Value;
extern lv_obj_t * ui_Running_Reps_Value;
extern lv_obj_t * ui_Running_Score_Value;
extern lv_obj_t * ui_Running_Score_Range;
extern lv_obj_t * ui_Running_Score_Align;
extern lv_obj_t * ui_Running_Score_Stable;
/* 左列「关键角度」三格的字段名 label（按动作动态改文字：膝角/肘角/共线…） */
extern lv_obj_t * ui_Running_Ang_Key1;
extern lv_obj_t * ui_Running_Ang_Key2;
extern lv_obj_t * ui_Running_Ang_Key3;
extern lv_obj_t * ui_Running_Time_Value;
extern lv_obj_t * ui_Running_Hold_Value;
extern lv_obj_t * ui_Running_Pass_Value;
extern lv_obj_t * ui_Running_Error_Label;
extern lv_obj_t * ui_Running_Status_Label;   /* 兼容保留（不再创建，恒为 NULL） */
/* 顶部系统状态单行的数值 label（fps / pose / person） */
extern lv_obj_t * ui_Running_Fps_Value;
extern lv_obj_t * ui_Running_PoseFps_Value;
extern lv_obj_t * ui_Running_Person_Value;
extern lv_obj_t * ui_Running_Tempo_Value;   /* 主卡「节奏」：本次 rep 用时 */
/* 画布顶层提示（暂停时显示）与倒计时大字 */
extern lv_obj_t * ui_Running_Hint_Label;
/* 俯卧撑/平板的方向提示（“← 请头朝左侧卧”）。深蹲时隐藏。 */
extern lv_obj_t * ui_Running_Dir_Hint;
extern lv_obj_t * ui_Running_Countdown_Label;
extern lv_obj_t * ui_Running_Btn_Start;
extern lv_obj_t * ui_Running_Btn_Pause;
extern lv_obj_t * ui_Running_Btn_End;

void ui_event_Screen_Workout_Running(lv_event_t * e);
void ui_Screen_Workout_Running_screen_init(void);
void ui_Screen_Workout_Running_screen_destroy(void);

/* 画布缓冲由本模块申请/释放，供 ui_workout.c 合成视频与骨架。
 * stride 是 LVGL 计算的行字节数（可能大于 宽*2），直接写缓冲时必须按它换行。 */
uint8_t *ui_Screen_Workout_Running_get_canvas_buf(void);
uint32_t ui_Screen_Workout_Running_get_canvas_stride(void);

#ifdef __cplusplus
}
#endif

#endif /* _UI_SCREEN_WORKOUT_RUNNING_H */
