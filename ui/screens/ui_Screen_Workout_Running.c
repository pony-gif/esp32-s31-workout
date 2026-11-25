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
#include "esp_log.h"

static const char *TAG = "ui_running";

lv_obj_t * ui_Screen_Workout_Running = NULL;
lv_obj_t * ui_Running_Canvas = NULL;
lv_obj_t * ui_Running_Deco_Frame = NULL;
lv_obj_t * ui_Running_Mode_Value = NULL;
lv_obj_t * ui_Running_Phase_Value = NULL;
lv_obj_t * ui_Running_Reps_Value = NULL;
lv_obj_t * ui_Running_Score_Value = NULL;
lv_obj_t * ui_Running_Score_Range = NULL;
lv_obj_t * ui_Running_Score_Align = NULL;
lv_obj_t * ui_Running_Score_Stable = NULL;
lv_obj_t * ui_Running_Ang_Key1 = NULL;
lv_obj_t * ui_Running_Ang_Key2 = NULL;
lv_obj_t * ui_Running_Ang_Key3 = NULL;
lv_obj_t * ui_Running_Time_Value = NULL;
lv_obj_t * ui_Running_Hold_Value = NULL;
lv_obj_t * ui_Running_Pass_Value = NULL;
lv_obj_t * ui_Running_Error_Label = NULL;
lv_obj_t * ui_Running_Status_Label = NULL;   /* 兼容保留，不再创建 */
/* 顶部系统状态单行数值 label（fps / pose / person） */
lv_obj_t * ui_Running_Fps_Value = NULL;
lv_obj_t * ui_Running_PoseFps_Value = NULL;
lv_obj_t * ui_Running_Tempo_Value = NULL;
lv_obj_t * ui_Running_Person_Value = NULL;
/* 画布顶层提示与倒计时大字（创建在 canvas 之后，天然盖在视频上） */
lv_obj_t * ui_Running_Hint_Label = NULL;
/* 俯卧撑/平板的方向提示：叠在视频顶部（俯卧撑时画面上方那块本来就是空的）。
 * 深蹲不显示，文案由 ui_workout.c 按 APP_CFG_POSE_ROT90_CLOCKWISE 选择。 */
lv_obj_t * ui_Running_Dir_Hint = NULL;
lv_obj_t * ui_Running_Countdown_Label = NULL;
lv_obj_t * ui_Running_Btn_Start = NULL;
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

static void on_start(lv_event_t * e)
{
    (void)e;
    ui_workout_dispatch(EVT_CMD_START_COUNTDOWN, 0);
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

/* 右侧 320px 参数看板的一行「名称 + 数值」：名称弱化、数值用强调色。
 * 所有行共用同一套 x 与行距，保证两列上下对齐。 */
#define UI_INFO_KEY_X    (492)
#define UI_INFO_KEY_W    (104)
#define UI_INFO_VAL_X    (600)
#define UI_INFO_VAL_W    (188)
#define UI_INFO_ROW_H    (27)
#define UI_INFO_STEP_Y   (25)   /* 训练参数行距（比原来 +3px，更易读） */

/* 次卡网格项：左列/右列各一个「标签 + 数值」，行高 26。
 * key_out 非空时回传字段名 label 指针（左列三格要按动作动态改文字）。 */
static lv_obj_t *add_grid_item(lv_obj_t *parent, const char *name, const char *init,
                               int32_t key_x, int32_t y, int32_t key_w,
                               int32_t val_x, int32_t val_w, lv_obj_t **key_out)
{
    lv_obj_t *key = ui_workout_make_label(parent, name, key_x, y, key_w, 26);
    lv_obj_set_style_text_color(key, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
    if (key_out != NULL) {
        *key_out = key;
    }
    lv_obj_t *val = ui_workout_make_label(parent, init, val_x, y, val_w, 26);
    /* 数值用 Montserrat 24px，并右对齐到列尾 → 形成整齐的表格观感。 */
    lv_obj_set_style_text_font(val, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(val, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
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

    /* ---- 配置校验与异常回退（需求 5.1.3 / 5.2.3 / 5.2.6） ----
     * 画布尺寸必须落在 [160, 480] 且非 0，否则回退 480x480 且不创建装饰框。
     * 用局部变量承载校验后的值，页面代码不散落魔法数字。 */
    int32_t canvas_w = (int32_t)APP_CFG_UI_CANVAS_W_PX;
    int32_t canvas_h = (int32_t)APP_CFG_UI_CANVAS_H_PX;
    int32_t canvas_x = (int32_t)APP_CFG_UI_CANVAS_X_PX;
    int32_t canvas_y = (int32_t)APP_CFG_UI_CANVAS_Y_PX;
    uint8_t deco_create = 1u;
    if (canvas_w <= 0 || canvas_h <= 0 || canvas_w > 480 || canvas_h > 480 ||
        canvas_w < 160 || canvas_h < 160) {
        ESP_LOGE(TAG, "video area config invalid: %dx%d, fallback 480x480, no deco",
                 (int)canvas_w, (int)canvas_h);
        canvas_w = 480;
        canvas_h = 480;
        canvas_x = 0;
        canvas_y = 0;
        deco_create = 0u;
    }
    int32_t deco_padding = (int32_t)APP_CFG_UI_DECO_PADDING_PX;
    if (deco_padding <= 0) {
        ESP_LOGW(TAG, "deco padding is %d, forced to 8", (int)deco_padding);
        deco_padding = 8;
    }
    const int32_t deco_w = canvas_w + deco_padding * 2;
    const int32_t deco_h = canvas_h + deco_padding * 2;
    const int32_t deco_x = canvas_x - deco_padding;
    const int32_t deco_y = canvas_y - deco_padding;
    const int32_t deco_border_w = (int32_t)APP_CFG_UI_DECO_BORDER_W_PX;
    const int32_t deco_radius = (int32_t)APP_CFG_UI_DECO_RADIUS_PX;

    /* ---- 装饰框：在画布之前创建 -> z 序在下，仅外边界可见（需求 5.2.1~5.2.4） ---- */
    if (deco_create != 0u) {
        ui_Running_Deco_Frame = lv_obj_create(ui_Screen_Workout_Running);
        if (ui_Running_Deco_Frame != NULL) {
            lv_obj_set_pos(ui_Running_Deco_Frame, deco_x, deco_y);
            lv_obj_set_size(ui_Running_Deco_Frame, deco_w, deco_h);
            lv_obj_set_style_bg_color(ui_Running_Deco_Frame, lv_color_hex(APP_CFG_UI_SKIN_PANEL), 0);
            lv_obj_set_style_bg_opa(ui_Running_Deco_Frame, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(ui_Running_Deco_Frame, lv_color_hex(APP_CFG_UI_SKIN_BORDER), 0);
            lv_obj_set_style_border_width(ui_Running_Deco_Frame, deco_border_w, 0);
            lv_obj_set_style_radius(ui_Running_Deco_Frame, deco_radius, 0);
            /* 不承载交互：不响应点击/滚动，不拦截视频区域触摸事件 */
            lv_obj_remove_flag(ui_Running_Deco_Frame, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        } else {
            /* LVGL 内存不足：跳过装饰框，画布仍正常创建显示 */
            ui_Running_Deco_Frame = NULL;
            ESP_LOGW(TAG, "deco frame create failed (no memory), skip deco");
        }
    }

    /* ---- 左侧视频画布：450x450 显示区域，源 240x240 等比缩放居中 ---- */
    ui_Running_Canvas = lv_canvas_create(ui_Screen_Workout_Running);
    lv_obj_set_pos(ui_Running_Canvas, canvas_x, canvas_y);
    lv_obj_set_size(ui_Running_Canvas, canvas_w, canvas_h);
    lv_obj_set_style_radius(ui_Running_Canvas, APP_CFG_UI_SKIN_RADIUS, 0);
    s_canvas_stride = lv_draw_buf_width_to_stride(canvas_w, LV_COLOR_FORMAT_RGB565);
    const size_t buf_bytes = (size_t)s_canvas_stride * (size_t)canvas_h;
    /* 64 字节对齐 + 多留 64B：训练页视频缩放走 PPA SRM 时直接写这块画布缓冲，
     * PPA 要求地址与 buffer_size 都按 cache line 对齐（msync 时 size 会向上取整）。 */
    s_canvas_buf = (uint8_t *)heap_caps_aligned_calloc(64, 1, buf_bytes + 64u,
                                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_canvas_buf != NULL) {
        lv_canvas_set_buffer(ui_Running_Canvas, s_canvas_buf,
                             canvas_w, canvas_h, LV_COLOR_FORMAT_RGB565);
        lv_canvas_fill_bg(ui_Running_Canvas, lv_color_hex(APP_CFG_UI_COLOR_BG), LV_OPA_COVER);
    }

    /* 画布顶层提示与倒计时（在 canvas 之后创建 -> 显示层级在视频之上）。
     * x/宽跟随画布（canvas_x/canvas_w），在视频显示区域内水平居中；
     * 提示用 24px，倒计时用 46px 大字。 */
    ui_Running_Hint_Label = ui_workout_make_label(ui_Screen_Workout_Running,
                                                  UI_STR_TAP_TO_START,
                                                  canvas_x, canvas_h / 2 - 20,
                                                  canvas_w, 40);
    lv_obj_set_style_text_align(ui_Running_Hint_Label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(ui_Running_Hint_Label, lv_color_hex(APP_CFG_UI_SKIN_HEADER), 0);
    lv_obj_set_style_bg_opa(ui_Running_Hint_Label, LV_OPA_70, 0);
    lv_obj_set_style_pad_all(ui_Running_Hint_Label, 6, 0);
    lv_obj_set_style_radius(ui_Running_Hint_Label, APP_CFG_UI_SKIN_RADIUS, 0);

    ui_Running_Countdown_Label = ui_workout_make_label(ui_Screen_Workout_Running, "3",
                                                       canvas_x, canvas_h / 2 - 48,
                                                       canvas_w, 96);
    lv_obj_set_style_text_font(ui_Running_Countdown_Label, &lv_font_montserrat_46, 0);
    lv_obj_set_style_text_align(ui_Running_Countdown_Label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(ui_Running_Countdown_Label,
                                lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    lv_obj_add_flag(ui_Running_Countdown_Label, LV_OBJ_FLAG_HIDDEN);   /* 默认隐藏 */

    /* 方向提示：叠在视频顶部（俯卧撑时人的头在左侧、画面上方是空的）。
     * 默认隐藏，只在俯卧撑/平板时由 ui_workout.c 打开并设置文案。 */
    ui_Running_Dir_Hint = ui_workout_make_label(ui_Screen_Workout_Running,
                                               UI_STR_DIR_HEAD_LEFT,
                                               canvas_x, canvas_y, canvas_w, 36);
    lv_obj_set_style_text_align(ui_Running_Dir_Hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(ui_Running_Dir_Hint, lv_color_hex(APP_CFG_UI_SKIN_HEADER), 0);
    lv_obj_set_style_bg_opa(ui_Running_Dir_Hint, LV_OPA_70, 0);
    lv_obj_set_style_pad_all(ui_Running_Dir_Hint, 6, 0);
    lv_obj_set_style_radius(ui_Running_Dir_Hint, APP_CFG_UI_SKIN_RADIUS, 0);
    lv_obj_add_flag(ui_Running_Dir_Hint, LV_OBJ_FLAG_HIDDEN);

    /* ---------- 右侧 320px 参数看板 ---------- */
    /* 顶部系统状态：三组「标签 + 数值」，中文标签用项目字库（20px），数值用 Montserrat 18px。 */
    (void)ui_workout_make_panel(ui_Screen_Workout_Running,
                                APP_CFG_UI_INFO_X_PX + 4, 8,
                                APP_CFG_UI_INFO_W_PX - 8, 30);
    {
        /* 三组「标签 + 数值」**统一用中文字库 20px**（同字体同基线，绝对对齐），
         * 组间距 88px：帧率 490 / 骨架 578 / 置信 666，右边界落在 566 / 654 / 788。 */
        lv_obj_t *k = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_SYS_FPS,
                                            UI_INFO_KEY_X, 11, 40, 26);
        lv_obj_set_style_text_color(k, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
        ui_Running_Fps_Value = ui_workout_make_label(ui_Screen_Workout_Running, "0",
                                                     UI_INFO_KEY_X + 40, 11, 36, 26);
        lv_obj_set_style_text_color(ui_Running_Fps_Value, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);

        lv_obj_t *pk = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_SYS_POSE,
                                             UI_INFO_KEY_X + 88, 11, 40, 26);
        lv_obj_set_style_text_color(pk, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
        ui_Running_PoseFps_Value = ui_workout_make_label(ui_Screen_Workout_Running, "0",
                                                         UI_INFO_KEY_X + 128, 11, 26, 26);
        lv_obj_set_style_text_color(ui_Running_PoseFps_Value, lv_color_hex(APP_CFG_UI_SKIN_OK), 0);

        lv_obj_t *p = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_SYS_PERSON,
                                            UI_INFO_KEY_X + 176, 11, 40, 26);
        lv_obj_set_style_text_color(p, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
        ui_Running_Person_Value = ui_workout_make_label(ui_Screen_Workout_Running, "0.00",
                                                        UI_INFO_KEY_X + 216, 11, 82, 26);
        lv_obj_set_style_text_color(ui_Running_Person_Value, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    }

    /* 标题 + 动作名：标题占左侧 170px，动作名右对齐放在同一行。 */
    ui_workout_make_title(ui_Screen_Workout_Running, UI_STR_RUN_TITLE,
                          APP_CFG_UI_INFO_X_PX + 12, 42, 170, 34);
    ui_Running_Mode_Value = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_SQUAT,
                                                  APP_CFG_UI_INFO_X_PX + 186, 42,
                                                  APP_CFG_UI_INFO_W_PX - 194, 26);
    lv_obj_set_style_text_align(ui_Running_Mode_Value, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(ui_Running_Mode_Value,
                                lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);

    /* ---- 主卡：次数 / 得分放大到 46px（关键参数），相位与节奏一行 ---- */
    (void)ui_workout_make_panel(ui_Screen_Workout_Running,
                                APP_CFG_UI_INFO_X_PX + 4, 80,
                                APP_CFG_UI_INFO_W_PX - 8, 140);

    lv_obj_t *rk = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_REPS_LABEL,
                                         490, 82, 140, 26);
    lv_obj_set_style_text_color(rk, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
    ui_Running_Reps_Value = ui_workout_make_label(ui_Screen_Workout_Running, "0",
                                                  490, 106, 150, 58);
    lv_obj_set_style_text_font(ui_Running_Reps_Value, &lv_font_montserrat_46, 0);
    lv_obj_set_style_text_color(ui_Running_Reps_Value,
                                lv_color_hex(APP_CFG_UI_SKIN_TEXT), 0);

    lv_obj_t *sk = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_SCORE_LABEL,
                                         644, 82, 140, 26);
    lv_obj_set_style_text_color(sk, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
    ui_Running_Score_Value = ui_workout_make_label(ui_Screen_Workout_Running, "0",
                                                   644, 106, 150, 58);
    lv_obj_set_style_text_font(ui_Running_Score_Value, &lv_font_montserrat_46, 0);
    lv_obj_set_style_text_color(ui_Running_Score_Value,
                                lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);

    lv_obj_t *phk = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_PHASE_LABEL,
                                          490, 180, 56, 26);
    lv_obj_set_style_text_color(phk, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
    ui_Running_Phase_Value = ui_workout_make_label(ui_Screen_Workout_Running,
                                                   UI_STR_PHASE_READY, 546, 180, 110, 26);
    lv_obj_set_style_text_color(ui_Running_Phase_Value,
                                lv_color_hex(APP_CFG_UI_SKIN_OK), 0);

    /* 「节奏」一行：标签与数值都用中文字库 20px、同一 y，基线完全对齐。 */
    lv_obj_t *tk = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_TEMPO_LABEL,
                                         664, 180, 40, 26);
    lv_obj_set_style_text_color(tk, lv_color_hex(APP_CFG_UI_SKIN_TEXT_DIM), 0);
    ui_Running_Tempo_Value = ui_workout_make_label(ui_Screen_Workout_Running, "0.0 s",
                                                   706, 180, 84, 26);
    lv_obj_set_style_text_color(ui_Running_Tempo_Value,
                                lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);

    /* ---- 次卡：2 列 × 3 行（幅度/对线/稳定 | 时间/保持/达标）---- */
    (void)ui_workout_make_panel(ui_Screen_Workout_Running,
                                APP_CFG_UI_INFO_X_PX + 4, 226,
                                APP_CFG_UI_INFO_W_PX - 8, 118);
    /* 左列：按当前动作动态显示关键角度（深蹲 膝角/左膝/右膝 → 俯卧撑 肘角/左肘/右肘
     * → 平板 共线/髋偏/躯干）；右列仍为 时间/保持/达标。 */
    ui_Running_Score_Range  = add_grid_item(ui_Screen_Workout_Running, UI_STR_ANG_KNEE,
                                            "-", 490, 234, 56, 548, 86, &ui_Running_Ang_Key1);
    ui_Running_Score_Align  = add_grid_item(ui_Screen_Workout_Running, UI_STR_ANG_LKNEE,
                                            "-", 490, 270, 56, 548, 86, &ui_Running_Ang_Key2);
    ui_Running_Score_Stable = add_grid_item(ui_Screen_Workout_Running, UI_STR_ANG_RKNEE,
                                            "-", 490, 306, 56, 548, 86, &ui_Running_Ang_Key3);
    ui_Running_Time_Value   = add_grid_item(ui_Screen_Workout_Running, UI_STR_TIME_LABEL,
                                            "0 s", 644, 234, 56, 702, 86, NULL);
    ui_Running_Hold_Value   = add_grid_item(ui_Screen_Workout_Running, UI_STR_HOLD_LABEL,
                                            "0.0 s", 644, 270, 56, 702, 86, NULL);
    ui_Running_Pass_Value   = add_grid_item(ui_Screen_Workout_Running, UI_STR_PASS_LABEL,
                                            UI_STR_FMT_PERCENT, 644, 306, 56, 702, 86, NULL);

    /* 错误提示条 */
    lv_obj_t *warn = ui_workout_make_panel(ui_Screen_Workout_Running,
                                           APP_CFG_UI_INFO_X_PX + 4, 352,
                                           APP_CFG_UI_INFO_W_PX - 8, 36);
    lv_obj_set_style_border_color(warn, lv_color_hex(APP_CFG_UI_SKIN_WARN), 0);
    lv_obj_set_style_bg_color(warn, lv_color_hex(APP_CFG_UI_SKIN_PANEL_DARK), 0);
    ui_Running_Error_Label = ui_workout_make_label(ui_Screen_Workout_Running, UI_STR_NO_ERROR,
                                                   APP_CFG_UI_INFO_X_PX + 12, 356,
                                                   APP_CFG_UI_INFO_W_PX - 24, 28);

    /* 三个按钮：开始 / 暂停 / 结束，各 96px、间距 10px，右端 792 < 800。 */
    ui_Running_Btn_Start = ui_workout_make_cta(ui_Screen_Workout_Running, UI_STR_BTN_START,
                                               484, 400, 96, 48, on_start);
    ui_Running_Btn_Pause = ui_workout_make_button(ui_Screen_Workout_Running, UI_STR_BTN_PAUSE,
                                                  590, 400, 96, 48, on_pause);
    ui_Running_Btn_End = ui_workout_make_cta(ui_Screen_Workout_Running, UI_STR_BTN_END,
                                             696, 400, 96, 48, on_end);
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
    ui_Running_Deco_Frame = NULL;   /* 子控件随屏幕对象级联释放，无需单独 lv_obj_del */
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
    ui_Running_Fps_Value = NULL;
    ui_Running_PoseFps_Value = NULL;
    ui_Running_Tempo_Value = NULL;
    ui_Running_Person_Value = NULL;
    ui_Running_Hint_Label = NULL;
    ui_Running_Dir_Hint = NULL;
    ui_Running_Countdown_Label = NULL;
    ui_Running_Btn_Start = NULL;
    ui_Running_Btn_Pause = NULL;
    ui_Running_Btn_End = NULL;
}
