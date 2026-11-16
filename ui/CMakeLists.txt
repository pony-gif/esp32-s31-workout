# SquareLine 元数据清单：咖啡机页面/组件/图片/字库已全部删除
SET(SOURCES
    screens/ui_Screen_Workout_Select.c
    screens/ui_Screen_Workout_Running.c
    screens/ui_Screen_Workout_Result.c
    ui_workout.c
    ui.c)

add_library(ui ${SOURCES})
