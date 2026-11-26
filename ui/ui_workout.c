/*
 * ui_workout.c —— 健身三页运行时（第 1 段）
 *
 * 线程规则（见 app_contract.md）：
 *   - 所有 lv_* 调用只发生在 ui_task（esp_lvgl_adapter 的 LVGL 线程）：
 *     页面 *_screen_init() 由 ui_init() 在该线程调用；本文件的 lv_timer
 *     回调也在该线程；handle_command() 只由 lv_timer 回调调用。
 *   - mock 任务只生成数据并投递 app_events，绝不触碰任何 LVGL 对象。
 *   - ADC 按键回调运行在按键任务，只调用 ui_workout_dispatch() 投递事件。
 *
 * 【第 2 段替换点】删除/替换本文件末尾的 mock_task 即可接入真实评估结果；
 * 只要继续投递 EVT_FRAME_READY（pose_frame_t*）与 EVT_POSTURE_WARN /
 * EVT_REP_COUNTED（eval_result_t*），页面代码与 diff 逻辑都不需要改。
 */
#include "ui_workout.h"

#include "ui.h"
#include "ui_strings.h"
#include "screens/ui_Screen_Workout_Select.h"
#include "screens/ui_Screen_Workout_Running.h"
#include "screens/ui_Screen_Workout_Result.h"

#include "app_config.h"
#include "app_events.h"
#include "mock_pose_source.h"
#include "pose_eval.h"
#include "pose_model.h"
#include "pose_source.h"

#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "driver/ppa.h"
#include "esp_cache.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bsp/button.h"
#include "iot_button.h"
#include "voice_prompt.h"

static const char *TAG = "ui_workout";

/* 事件泵单次 drain 上限。 */
static const uint32_t DRAIN_MAX_EVENTS = 32u;

/* 多缓冲：生产者任务轮转写入，保证 UI 读取时指针内容不会被当场覆盖。
 * frame 是数据源原始帧，filtered 是滤波后供 UI 画骨架与算角度的帧（同源），
 * eval 是真实 pose_eval 管线的输出。
 * 缓冲数：推理 3 fps、UI 66 ms，正常只需 2 个；但触摸 I2C 卡死时 LVGL 会阻塞 1 s+，
 * 期间生产者能写 3 帧以上 —— 2 个缓冲会被覆盖，UI 拿到的 frame/eval 来自不同帧
 * （表现为「骨架和数字对不上」）。4 个缓冲把这个窗口拉到 1.3 s 以上。 */
#define UI_PACKET_SLOTS (4u)
typedef struct {
    pose_frame_t  frame;
    pose_frame_t  filtered;
    eval_result_t eval;
} ui_workout_packet_t;
static ui_workout_packet_t s_packets[UI_PACKET_SLOTS];
static uint8_t s_packet_toggle;

static app_event_bus_t *s_bus;
static mock_pose_source_t s_mock;
static pose_eval_t s_eval;
static uint8_t s_height_user_set;
static uint8_t s_scale_warn_logged;
static uint8_t s_source_logged;
/* 连续丢检帧数：单帧漏检时保持骨架，超过 APP_CFG_POSE_HOLD_FRAMES 才隐藏。 */
static uint16_t s_pose_hold;

/* 视频帧三缓冲 + 采集/推理/渲染三方解耦：
 *   - 采集任务（15 fps）只写 s_grab_idx 指向的槽，写完后发布 s_display_idx；
 *   - 渲染（LVGL 定时器，15 fps）只读 s_display_idx 指向的槽；
 *   - 推理任务先 memcpy 一份到 s_infer_buf，再跑 ~235 ms 的前向。
 * 三方读写的槽互不重叠（或读私有副本），因此画面不再被推理节奏拖住，也无需加锁。 */
#define UI_NO_FRAME_IDX             (0xFFu)
#define UI_FRAME_SLOTS              (3u)
static uint8_t *s_pose_frames[UI_FRAME_SLOTS];
static volatile uint8_t  s_display_idx;     /* 最新完成、供渲染/推理读取的槽 */
static volatile uint8_t  s_grab_idx;        /* 采集任务正在写入的槽 */
static volatile uint16_t s_frame_w[UI_FRAME_SLOTS];
static volatile uint16_t s_frame_h[UI_FRAME_SLOTS];
static uint8_t *s_infer_buf;                /* 推理私有帧副本（与采集/渲染隔离） */
/* 俯卧撑/平板：推理输入旋转 90° 后的副本（尺寸同 s_infer_buf）。
 * 只有 s_rot_buf 被送进模型，关键点在模型输出后立即反变换回原图坐标，
 * 所以视频预览与骨架仍使用原始坐标系。 */
static uint8_t *s_rot_buf;

/* 训练页视频缩放：优先 PPA SRM（240x240 -> 450x450），失败自动回退软件逐像素。 */
static ppa_client_handle_t s_ppa_srm;
static uint8_t  s_ppa_state;                /* 0=未尝试 1=可用 2=不可用(已回退) */
static uint32_t s_video_ppa_cnt;            /* 诊断：PPA 路径命中帧数 */
static uint32_t s_video_sw_cnt;             /* 诊断：软件回退帧数 */

static pose_frame_t s_last_frame;
static volatile uint8_t s_has_frame;   /* 生产者（无人时）会清 0，让 UI 别画旧骨架 */
static uint8_t s_video_logged;

/* ---- 骨架插帧状态（推理 3 fps -> 绘制 15 fps）----
 * s_prev_frame 是"上一帧"，用于和 s_last_frame 一起估速度；
 * s_last_rx_ms / s_prev_rx_ms 记录这两帧到达 UI 的时刻（lv_tick，与定时器同源），
 * 不能用 pose_frame_t.timestamp_ms —— 那是推理刚产出时的时间，等 UI 拿到已经过了一个周期。 */
static pose_frame_t s_prev_frame;
static uint32_t     s_prev_rx_ms;
static uint8_t      s_prev_valid;
static uint32_t     s_last_rx_ms;
static pose_frame_t s_draw_frame;      /* 插值后的待绘制帧（不改动 s_last_frame 真值） */
static volatile uint32_t s_video_frame_count;  /* 采集成功帧数（单调递增，渲染签名用） */
/* 画布内容签名：帧计数 + 骨架更新序号 + 骨架有无。三者都没变时画布内容必然不变，
 * 跳过整幅 450x450 blit + 骨架绘制 + invalidate。
 * 注意：早期版本用「缓冲索引」当判据，而索引与帧计数是在两个不同 tick 更新的，
 * 导致同一帧被重绘两次 —— 现在只用计数/序号，一次变化只渲染一次。 */
static uint8_t s_render_sig_valid;
static uint32_t s_render_sig_count;
static uint32_t s_render_sig_pose_seq;
static uint8_t s_render_sig_has_frame;
static volatile uint32_t s_pose_seq;        /* 每收到一帧新骨架 +1（生产者写、UI 读） */
static int16_t s_map_x[APP_CFG_UI_CANVAS_W_PX];
static int16_t s_map_y[APP_CFG_UI_CANVAS_H_PX];
static int32_t s_view_x0, s_view_y0, s_view_w, s_view_h;
static int32_t s_src_w, s_src_h;
static uint8_t s_video_map_ready;

/* 画布直写：所有像素都写进这块缓冲，最后只 invalidate 一次，
 * 避免 lv_canvas_set_px() 每个像素都触发一次重绘导致的闪烁。 */
static uint8_t  *s_draw_buf;
static uint32_t  s_draw_stride;

/* 运动页自绘视频时关掉工厂主屏预览渲染，离开时恢复。 */
static uint8_t s_preview_off;

/* 模型运行状态（生产者写、UI 读；都是单值标量，volatile 足够）。 */
static volatile uint8_t  s_model_ready;
static volatile uint32_t s_model_ok_cnt;
static volatile uint32_t s_model_none_cnt;
static volatile float    s_last_box_score;
static volatile uint8_t  s_last_valid_kp;
static volatile uint32_t s_last_infer_ms;
/* 分段耗时（pre=预处理 net=模型推理 post=后处理），定位 250ms 瓶颈用 */
static volatile uint32_t s_last_pre_ms;
static volatile uint32_t s_last_net_ms;
static volatile uint32_t s_last_post_ms;
/* net 窗口统计：每次 [pose] 日志输出 min/avg/max 后清零。
 * 单点 net 看不出趋势，而 net 对 PSRAM 带宽争用极敏感（45Hz vs 58Hz 差 70ms），
 * 需要窗口内的分布才能判断一次改动到底有没有效果。 */
static uint32_t s_net_win_n;
static uint32_t s_net_win_sum;
static uint32_t s_net_win_min = 0xFFFFFFFFu;
static uint32_t s_net_win_max;

static void ui_net_stats_add(uint32_t net_ms)
{
    if (net_ms == 0u) {
        return;
    }
    s_net_win_n++;
    s_net_win_sum += net_ms;
    if (net_ms < s_net_win_min) {
        s_net_win_min = net_ms;
    }
    if (net_ms > s_net_win_max) {
        s_net_win_max = net_ms;
    }
}
static ui_state_t s_state;
static ui_workout_result_t s_result;
static lv_timer_t *s_timer;
static TaskHandle_t s_mock_task;
static TaskHandle_t s_grab_task;
static volatile uint8_t s_mock_running;
static volatile uint8_t s_paused;
static volatile uint8_t s_on_running_page;
/* 当前是否停在结果页：ADC 按键的 MODE 在结果页语义是"再来一组"，
 * 在训练页是"开始/暂停"，两个页面 s_on_running_page 都是 0/1 之外的组合，
 * 单靠它区分不开，所以单独记一个标志。 */
static volatile uint8_t s_on_result_page;
#if APP_CFG_UI_AUTOSTART_TRAINING
static volatile uint8_t s_autostart_pending;   /* 实测用：等 LVGL 定时器切页 */
#endif

/* 3 秒倒计时与训练计时（都在 ui_task 内读写，无需加锁）。
 * s_countdown_left > 0 表示倒计时进行中，此时 s_paused 保持 1；
 * 归零那一刻开始训练并把训练计时清零。 */
static uint8_t  s_countdown_left;
static uint32_t s_countdown_tick_ms;
static uint32_t s_train_ms;          /* 训练已进行毫秒，倒计时结束后从 0 累加 */
static uint32_t s_last_train_tick_ms;/* 上次累加计时的 tick，避免切页/暂停后 dt 突跳 */
static uint8_t  s_time_shown;        /* time 标签上次显示的秒数，用于 diff 更新 */

static uint32_t s_height_cm = APP_CFG_UI_HEIGHT_DEFAULT_CM;
static int32_t  s_mode = WORKOUT_SQUAT;

/* 刷新统计：每秒打印一次，供论文的「无效重绘」对照实验使用。
 * 同时统计视频取帧成功/失败与骨架事件数，实机一眼定位链路断点。 */
static uint32_t s_canvas_redraws;
static uint32_t s_label_updates;
/* 状态栏 fps = 采集任务每秒成功取到的**新帧数**（原来是画布重绘次数，偏高）。
 * s_render_win / s_log_prev_frames 只用于串口日志窗口诊断。 */
static volatile uint32_t s_disp_fps;
static uint32_t s_prev_frame_count;
static uint32_t s_prev_rep_ms;     /* 上次显示的 rep 用时（避免重复 set_text） */
/* 左列「关键角度」当前对应的动作（-1 = 尚未设置，强制首次刷新字段名） */
static int32_t s_ang_mode = -1;
/* 骨架帧率：每秒新增的骨架帧数（推理真实产出），与画面 fps 区分开。 */
static volatile uint32_t s_pose_fps;
static uint32_t s_prev_pose_fps;
/* 推理任务真实产出的帧数（单调递增）。状态栏的 pose 必须用它算 ——
 * 用 s_pose_seq（UI 侧消费次数）统计会在 LVGL 被触摸 I2C 阻塞时假低：
 * 卡 1 s 期间推理产出 3 帧，阻塞结束一次 drain 只算 1 帧，屏幕上就显示 0/1。 */
static volatile uint32_t s_pose_produced;
static uint32_t s_prev_pose_produced;
static uint32_t s_render_win;
static uint32_t s_log_prev_frames;
static uint32_t s_last_log_tick;
static uint32_t s_last_status_tick;   /* 状态栏 1 s 刷新节拍，与串口日志解耦 */
static uint32_t s_video_ok;
static uint32_t s_video_fail;
static uint32_t s_frame_events;

/* ---------------------------------------------------------------- helpers */

/* 排版统一入口：文案为中文，统一用 SourceHanSansSC 16px CJK 字库
 * （lv_font_source_han_sans_sc_16_cjk，sdkconfig 已启用）；数值控件显式用
 * lv_font_montserrat_46/24/18/14 保持字号观感。不再依赖任何 SquareLine 字库。 */
static void ui_workout_style_text(lv_obj_t *lab, const lv_font_t *font, uint32_t color)
{
    lv_obj_set_style_text_font(lab, font, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(color), 0);
}

void ui_workout_skin_screen(lv_obj_t *screen)
{
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(APP_CFG_UI_SKIN_BG), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    /* 咖啡机资源已完全移除：用 LVGL 原生竖向渐变，不依赖任何图片资源。 */
    lv_obj_set_style_bg_grad_color(screen, lv_color_hex(APP_CFG_UI_SKIN_GRAD), 0);
    lv_obj_set_style_bg_grad_dir(screen, LV_GRAD_DIR_VER, 0);
}

lv_obj_t *ui_workout_make_panel(lv_obj_t *parent, int32_t x, int32_t y,
                                int32_t w, int32_t h)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_remove_style_all(panel);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, w, h);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(panel, lv_color_hex(APP_CFG_UI_SKIN_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(panel, APP_CFG_UI_SKIN_RADIUS, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(APP_CFG_UI_SKIN_BORDER), 0);
    lv_obj_set_style_border_opa(panel, 120, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    return panel;
}

lv_obj_t *ui_workout_make_label(lv_obj_t *parent, const char *text,
                                int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *lab = lv_label_create(parent);
    lv_label_set_text(lab, text);
    lv_obj_set_pos(lab, x, y);
    lv_obj_set_size(lab, w, h);
    /* 默认左对齐（表格化排版更整齐）；需要居中的控件（画布提示 / 倒计时 / 按钮）各自显式设置。 */
    ui_workout_style_text(lab, &ui_font_cjk20, APP_CFG_UI_SKIN_TEXT);
    return lab;
}

lv_obj_t *ui_workout_make_title(lv_obj_t *parent, const char *text,
                                int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *lab = ui_workout_make_label(parent, text, x, y, w, h);
    /* 标题按内容选字号：纯 ASCII（workout / result）用 Montserrat 32px，
     * 含中文（训练中）才退回 CJK 16px —— 内置 CJK 字体只有 14/16px 两档。 */
    uint8_t ascii_only = 1u;
    for (const char *p = text; *p != '\0'; ++p) {
        if ((uint8_t)*p >= 0x80u) {
            ascii_only = 0u;
            break;
        }
    }
    lv_obj_set_style_text_font(lab,
                               (ascii_only != 0u) ? &lv_font_montserrat_32
                                                  : &ui_font_cjk20, 0);
    return lab;
}

lv_obj_t *ui_workout_make_button(lv_obj_t *parent, const char *text,
                                 int32_t x, int32_t y, int32_t w, int32_t h,
                                 lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, APP_CFG_UI_SKIN_RADIUS, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(APP_CFG_UI_SKIN_PANEL), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(APP_CFG_UI_SKIN_BORDER), 0);
    lv_obj_set_style_shadow_width(btn, 10, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(0x000000u), 0);
    lv_obj_set_style_shadow_opa(btn, 100, 0);
    /* 按下反馈沿用咖啡机组件的做法：改背景与描边。 */
    lv_obj_set_style_bg_color(btn, lv_color_hex(APP_CFG_UI_SKIN_ACCENT_DARK), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(btn, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lab = lv_label_create(btn);
    lv_label_set_text(lab, text);
    lv_obj_set_align(lab, LV_ALIGN_CENTER);
    ui_workout_style_text(lab, &ui_font_cjk20, APP_CFG_UI_SKIN_TEXT);
    return btn;
}

lv_obj_t *ui_workout_make_cta(lv_obj_t *parent, const char *text,
                              int32_t x, int32_t y, int32_t w, int32_t h,
                              lv_event_cb_t cb)
{
    lv_obj_t *btn = ui_workout_make_button(parent, text, x, y, w, h, cb);
    lv_obj_set_style_bg_color(btn, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    lv_obj_set_style_border_width(btn, 3, 0);
    lv_obj_set_style_radius(btn, APP_CFG_UI_SKIN_RADIUS_LG, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(APP_CFG_UI_SKIN_ACCENT), 0);
    lv_obj_set_style_shadow_opa(btn, 110, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(APP_CFG_UI_SKIN_ACCENT_DARK), LV_STATE_PRESSED);
    lv_obj_t *lab = lv_obj_get_child(btn, 0);
    if (lab != NULL) {
        /* 主 CTA 文字同样用项目字库（中文“开始/再来一组”），深色文字保证对比。 */
        lv_obj_set_style_text_font(lab, &ui_font_cjk20, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(APP_CFG_UI_SKIN_HEADER), 0);
    }
    return btn;
}

/* ------------------------------------- 画布直写（不再逐像素 invalidate） */

/* 0xRRGGBB -> RGB565，与 LVGL 的 LV_COLOR_FORMAT_RGB565 布局一致。 */
static inline uint16_t ui_rgb565(uint32_t rgb888)
{
    return (uint16_t)(((rgb888 >> 8) & 0xF800u) |
                      ((rgb888 >> 5) & 0x07E0u) |
                      ((rgb888 >> 3) & 0x001Fu));
}

static inline void ui_px(int32_t x, int32_t y, uint16_t color)
{
    if (s_draw_buf == NULL || s_draw_stride == 0u || x < 0 || y < 0 ||
        x >= (int32_t)APP_CFG_UI_CANVAS_W_PX || y >= (int32_t)APP_CFG_UI_CANVAS_H_PX) {
        return;
    }
    ((uint16_t *)(s_draw_buf + (size_t)y * s_draw_stride))[x] = color;
}

static void ui_draw_dot(int32_t cx, int32_t cy, uint16_t color)
{
    const int32_t r = (int32_t)APP_CFG_UI_DOT_RADIUS_PX;
    for (int32_t dy = -r; dy <= r; ++dy) {
        for (int32_t dx = -r; dx <= r; ++dx) {
            if (dx * dx + dy * dy <= r * r) {
                ui_px(cx + dx, cy + dy, color);
            }
        }
    }
}

/* Bresenham 直线，用线宽常量做简单加粗。 */
static void ui_draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint16_t color)
{
    int32_t dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = -((y1 > y0) ? (y1 - y0) : (y0 - y1));
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;
    const int32_t half = (int32_t)APP_CFG_UI_LINE_WIDTH_PX / 2;
    for (;;) {
        for (int32_t oy = -half; oy <= half; ++oy) {
            ui_px(x0, y0 + oy, color);
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* 官方 SKELETON 的 12 段，与 app_types.h 的枚举注释一一对应。 */
static const uint8_t SKELETON[12][2] = {
    { 5, 7 }, { 7, 9 }, { 6, 8 }, { 8, 10 }, { 5, 6 }, { 5, 11 },
    { 6, 12 }, { 11, 12 }, { 11, 13 }, { 13, 15 }, { 12, 14 }, { 14, 16 }
};
#define SKELETON_COUNT (sizeof(SKELETON) / sizeof(SKELETON[0]))

static uint16_t ui_bone_color(uint8_t a)
{
    /* 左侧关键点为奇数索引 5/7/9/11/13/15，右侧为偶数 6/8/10/12/14/16。 */
    if (a == 5u || a == 6u || a == 11u || a == 12u) {
        return ui_rgb565(APP_CFG_UI_COLOR_MID);
    }
    return (a % 2u == 1u) ? ui_rgb565(APP_CFG_UI_COLOR_LEFT)
                          : ui_rgb565(APP_CFG_UI_COLOR_RIGHT);
}

/* --------------------------------------------- 视频 + 骨架共用坐标变换 */

/*
 * 摄像头实际输出由 pose_source_try_frame() 运行时给出（本机是 240x240，
 * 不是契约里写的 QVGA 320x240）。视频按这套等比变换缩放进 400x300 画布，
 * 骨架的 17 个点用同一变换映射，两者才会严格叠在一起。
 * 1024 定点计算并预生成查表，避免每个像素做浮点除法。
 */
static void ui_video_update_map(int32_t sw, int32_t sh)
{
    const int32_t cw = (int32_t)APP_CFG_UI_CANVAS_W_PX;
    const int32_t ch = (int32_t)APP_CFG_UI_CANVAS_H_PX;
    const int32_t scale_x = (cw * 1024) / sw;
    const int32_t scale_y = (ch * 1024) / sh;
    const int32_t scale = (scale_x < scale_y) ? scale_x : scale_y;
    int32_t dw = (sw * scale) >> 10;
    int32_t dh = (sh * scale) >> 10;
    if (dw > cw) { dw = cw; }
    if (dh > ch) { dh = ch; }
    if (dw < 1) { dw = 1; }
    if (dh < 1) { dh = 1; }

    s_view_x0 = (cw - dw) / 2;
    s_view_y0 = (ch - dh) / 2;
    s_view_w = dw;
    s_view_h = dh;
    s_src_w = sw;
    s_src_h = sh;

    for (int32_t x = 0; x < cw; ++x) {
        const int32_t rel = x - s_view_x0;
        s_map_x[x] = (rel >= 0 && rel < dw) ? (int16_t)((rel * sw) / dw) : (int16_t)-1;
    }
    for (int32_t y = 0; y < ch; ++y) {
        const int32_t rel = y - s_view_y0;
#if APP_CFG_UI_VIDEO_FLIP_V
        /* 上下翻转：显示行 rel 取源帧的镜像行，留边(-1)保持不变。 */
        const int16_t src_y = (rel >= 0 && rel < dh)
                                  ? (int16_t)(sh - 1 - (rel * sh) / dh) : (int16_t)-1;
#else
        const int16_t src_y = (rel >= 0 && rel < dh) ? (int16_t)((rel * sh) / dh) : (int16_t)-1;
#endif
        s_map_y[y] = src_y;
    }
    s_video_map_ready = 1u;
}

/* 骨架坐标（原图像素）映射到画布，含 letterbox 偏移。 */
static int16_t ui_map_x(float x)
{
    int32_t v = (s_video_map_ready == 0u)
                    ? (int32_t)(x * (float)APP_CFG_UI_CANVAS_W_PX / (float)APP_CFG_IMG_W_PX)
                    : s_view_x0 + (int32_t)(x * (float)s_view_w / (float)s_src_w);
    if (v < 0) { v = 0; }
    if (v >= (int32_t)APP_CFG_UI_CANVAS_W_PX) { v = (int32_t)APP_CFG_UI_CANVAS_W_PX - 1; }
    return (int16_t)v;
}
static int16_t ui_map_y(float y)
{
    /* 纯正向映射：源 y -> 画布 y。上下翻转不在这里做，
     * 而是和视频一样统一在显示坐标层处理（见 ui_workout_draw_pose），
     * 保证骨架与画面用同一套、可独立验证的翻转。 */
    int32_t v = (s_video_map_ready == 0u)
                    ? (int32_t)(y * (float)APP_CFG_UI_CANVAS_H_PX / (float)APP_CFG_IMG_H_PX)
                    : s_view_y0 + (int32_t)(y * (float)s_view_h / (float)s_src_h);
    if (v < 0) { v = 0; }
    if (v >= (int32_t)APP_CFG_UI_CANVAS_H_PX) { v = (int32_t)APP_CFG_UI_CANVAS_H_PX - 1; }
    return (int16_t)v;
}

/* 单遍写完整画布：有效区取视频像素，letterbox 留边直接写底色。
 * 不再「先 fill_bg 再覆盖」，避免两阶段写入被 LVGL flush 撞见产生闪烁。 */
static void ui_video_blit(const uint8_t *frame, int32_t sw)
{
    const uint16_t bg = ui_rgb565(APP_CFG_UI_COLOR_BG);
    const int32_t cw = (int32_t)APP_CFG_UI_CANVAS_W_PX;
    const int32_t ch = (int32_t)APP_CFG_UI_CANVAS_H_PX;
    for (int32_t y = 0; y < ch; ++y) {
        uint16_t *dst = (uint16_t *)(s_draw_buf + (size_t)y * s_draw_stride);
        const int16_t sy = s_map_y[y];
        const uint16_t *src = (sy >= 0 && s_video_map_ready != 0u)
                                  ? (const uint16_t *)frame + (size_t)sy * (size_t)sw
                                  : NULL;
        for (int32_t x = 0; x < cw; ++x) {
            const int16_t sx = s_map_x[x];
            if (src == NULL || sx < 0) {
                dst[x] = bg;
                continue;
            }
            uint16_t px = src[sx];
#if APP_CFG_UI_VIDEO_SWAP_RGB565
            px = (uint16_t)((px >> 8) | (px << 8));
#endif
            dst[x] = px;
        }
    }
}

static void ui_canvas_clear(void)
{
    const uint16_t bg = ui_rgb565(APP_CFG_UI_COLOR_BG);
    const int32_t cw = (int32_t)APP_CFG_UI_CANVAS_W_PX;
    const int32_t ch = (int32_t)APP_CFG_UI_CANVAS_H_PX;
    for (int32_t y = 0; y < ch; ++y) {
        uint16_t *dst = (uint16_t *)(s_draw_buf + (size_t)y * s_draw_stride);
        for (int32_t x = 0; x < cw; ++x) {
            dst[x] = bg;
        }
    }
}

/* PPA SRM 硬件缩放：把源帧 (sw x sh) 等比放大到画布有效区 (s_view_w x s_view_h)。
 * 只在「画布无行内 padding 且不需要上下翻转」时可用；任何失败都置 s_ppa_state=2
 * 并回退到上面的软件逐像素路径，保证功能不退化。 */
static bool ui_video_blit_ppa(const uint8_t *frame, int32_t sw, int32_t sh)
{
#if APP_CFG_UI_VIDEO_PPA_SCALE
    if (frame == NULL || s_draw_buf == NULL || sw <= 0 || sh <= 0) {
        return false;
    }
    /* PPA 的 out.pic_w 就是图宽，所以画布 stride 必须等于 w*2（无行内 padding）。 */
    if (s_draw_stride != (uint32_t)APP_CFG_UI_CANVAS_W_PX * 2u) {
        return false;
    }
    /* 上下翻转只在软件路径实现（PPA 镜像轴与画布坐标不一致，避免两套翻转逻辑）。 */
    if (APP_CFG_UI_VIDEO_FLIP_V != 0u) {
        return false;
    }
    if (s_video_map_ready == 0u || s_view_w <= 0 || s_view_h <= 0) {
        return false;
    }

    if (s_ppa_state == 0u) {
        const ppa_client_config_t client_cfg = {
            .oper_type = PPA_OPERATION_SRM,
            .max_pending_trans_num = 1,
        };
        if (ppa_register_client(&client_cfg, &s_ppa_srm) != ESP_OK) {
            s_ppa_state = 2u;
            ESP_LOGW(TAG, "PPA SRM client register failed, video scaling falls back to software");
            return false;
        }
        s_ppa_state = 1u;
        ESP_LOGI(TAG, "video scaling uses PPA SRM (%ldx%ld -> %ldx%ld @%ld,%ld)",
                 (long)sw, (long)sh, (long)s_view_w, (long)s_view_h,
                 (long)s_view_x0, (long)s_view_y0);
    }
    if (s_ppa_state != 1u) {
        return false;
    }

    /* 源不是正方形时 PPA 只缩放有效区，letterbox 留边先铺底色（240x240 源不触发）。 */
    if (s_view_w != (int32_t)APP_CFG_UI_CANVAS_W_PX ||
        s_view_h != (int32_t)APP_CFG_UI_CANVAS_H_PX) {
        ui_canvas_clear();
    }

    ppa_srm_oper_config_t srm = {
        .in = {
            .buffer = (void *)frame,
            .pic_w = (uint32_t)sw,
            .pic_h = (uint32_t)sh,
            .block_w = (uint32_t)sw,
            .block_h = (uint32_t)sh,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = s_draw_buf,
            .buffer_size = (size_t)s_draw_stride * (size_t)APP_CFG_UI_CANVAS_H_PX,
            .pic_w = (uint32_t)APP_CFG_UI_CANVAS_W_PX,
            .pic_h = (uint32_t)APP_CFG_UI_CANVAS_H_PX,
            .block_offset_x = (uint32_t)s_view_x0,
            .block_offset_y = (uint32_t)s_view_y0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = (float)s_view_w / (float)sw,
        .scale_y = (float)s_view_h / (float)sh,
        .byte_swap = false,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    /* PPA / cache 约束：
     * - out.buffer 地址与 out.buffer_size 必须按 64B（cache line）对齐；
     * - M2C 方向不允许带 ESP_CACHE_MSYNC_FLAG_UNALIGNED，所以 size 先按 64B 取整
     *   （画布缓冲在分配时已多留 64B 余量）。 */
    const size_t src_bytes = ((size_t)sw * (size_t)sh * 2u) & ~(size_t)63u;
    (void)esp_cache_msync((void *)frame, src_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    const size_t out_bytes = (size_t)s_draw_stride * (size_t)APP_CFG_UI_CANVAS_H_PX;
    const size_t out_bytes_aligned = (out_bytes + 63u) & ~(size_t)63u;
    srm.out.buffer_size = out_bytes_aligned;

    esp_err_t ret = ppa_do_scale_rotate_mirror(s_ppa_srm, &srm);
    if (ret != ESP_OK) {
        s_ppa_state = 2u;
        ESP_LOGW(TAG, "PPA SRM video scale failed (%s), falling back to software",
                 esp_err_to_name(ret));
        return false;
    }
    (void)esp_cache_msync(s_draw_buf, out_bytes_aligned, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    return true;
#else
    (void)frame;
    (void)sw;
    (void)sh;
    return false;
#endif
}

/* 在视频背景上叠加骨架：全部直写缓冲，最后只 invalidate 一次。 */
static void ui_workout_draw_pose(const pose_frame_t *frame)
{
    int16_t xs[APP_KP_COUNT];
    int16_t ys[APP_KP_COUNT];
    uint8_t valid[APP_KP_COUNT];
    for (uint32_t i = 0u; i < APP_KP_COUNT; ++i) {
        /* 官方 valid() 约定：x>0 && y>0，无效点跳过。 */
        valid[i] = (frame->kp[i].x > 0.0f && frame->kp[i].y > 0.0f &&
                    frame->kp[i].score >= APP_CFG_KP_SCORE_MIN) ? 1u : 0u;
        xs[i] = ui_map_x(frame->kp[i].x);
        ys[i] = ui_map_y(frame->kp[i].y);
#if APP_CFG_UI_VIDEO_FLIP_V
        /* 骨架与视频同翻转：先把关键点正向映射到画布，再对画布 y 做镜像。
         * 只对有效区内的点翻转，letterbox 留边区不画点，无需特殊处理。 */
        ys[i] = (int16_t)(APP_CFG_UI_CANVAS_H_PX - 1 - ys[i]);
#endif
    }
    for (uint32_t i = 0u; i < SKELETON_COUNT; ++i) {
        const uint8_t a = SKELETON[i][0];
        const uint8_t b = SKELETON[i][1];
        if (valid[a] != 0u && valid[b] != 0u) {
            ui_draw_line(xs[a], ys[a], xs[b], ys[b], ui_bone_color(a));
        }
    }
    for (uint32_t i = 0u; i < APP_KP_COUNT; ++i) {
        if (valid[i] != 0u) {
            ui_draw_dot(xs[i], ys[i], ui_bone_color((uint8_t)i));
        }
        s_state.kp_x[i] = xs[i];
        s_state.kp_y[i] = ys[i];
        s_state.kp_valid[i] = valid[i];
    }
    s_state.frame_id = frame->frame_id;
}

/* 事件泵缓存最新骨架：传进来的是模型/数据源的**原始帧**，
 * 不再经过 5 帧滑动平均，避免骨架比画面滞后半秒。 */
void ui_workout_render_frame(const pose_frame_t *frame)
{
    if (frame == NULL) {
        return;
    }
    /* 插帧需要"上一帧 + 两帧到达间隔"来估速度：先把旧的 s_last_frame 挪到 prev。 */
    if (s_has_frame != 0u) {
        s_prev_frame = s_last_frame;
        s_prev_rx_ms = s_last_rx_ms;
        s_prev_valid = 1u;
    }
    s_last_frame = *frame;
    s_last_rx_ms = lv_tick_get();
    s_has_frame = 1u;
    s_pose_seq++;   /* 骨架更新序号：渲染侧据此判断「画面内容是否变化」 */
}

/* 用最近两帧关键点的位移速度，把骨架外推到 now_ms 时刻。
 * 只做"有限外推"（最多 APP_CFG_POSE_EXTRAP_MAX_MS），且：
 *   - 任一侧缺失的点保持当前帧原值（不猜）；
 *   - 两帧间隔异常（过小/掉帧过大）时退化为"直接画最新帧"。
 * 返回 1 表示 s_draw_frame 可用于绘制。 */
static uint8_t ui_pose_interp(uint32_t now_ms)
{
    if (s_has_frame == 0u) {
        return 0u;
    }
    s_draw_frame = s_last_frame;
#if APP_CFG_POSE_INTERP_ENABLED
    if (s_prev_valid == 0u) {
        return 1u;
    }
    const uint32_t dt = (s_last_rx_ms > s_prev_rx_ms) ? (s_last_rx_ms - s_prev_rx_ms) : 0u;
    if (dt < APP_CFG_POSE_INTERP_MIN_DT_MS || dt > APP_CFG_POSE_INTERP_MAX_DT_MS) {
        return 1u;   /* 间隔不可信：不估速度，直接画最新帧 */
    }
    uint32_t age = now_ms - s_last_rx_ms;
    if (age > APP_CFG_POSE_EXTRAP_MAX_MS) {
        age = APP_CFG_POSE_EXTRAP_MAX_MS;
    }
    if (age == 0u) {
        return 1u;
    }
    /* 外推强度降到 0.5：只走一半时间，宁可看着"慢一点"也不要过冲。
     * 配合下面的死区/上限，静止时基本完全不外推。 */
    const float k = ((float)age / (float)dt) * APP_CFG_POSE_EXTRAP_GAIN;
    const float lo2 = APP_CFG_POSE_EXTRAP_DEADBAND_PX * APP_CFG_POSE_EXTRAP_DEADBAND_PX;
    const float hi2 = APP_CFG_POSE_EXTRAP_MAX_STEP_PX * APP_CFG_POSE_EXTRAP_MAX_STEP_PX;
    for (uint32_t i = 0u; i < APP_KP_COUNT; ++i) {
        const float px = s_prev_frame.kp[i].x;
        const float py = s_prev_frame.kp[i].y;
        const float cx = s_last_frame.kp[i].x;
        const float cy = s_last_frame.kp[i].y;
        if (px <= 0.0f || py <= 0.0f || cx <= 0.0f || cy <= 0.0f) {
            continue;   /* 上一帧或当前帧该点无效：不外推 */
        }
        const float dx = cx - px;
        const float dy = cy - py;
        const float step2 = dx * dx + dy * dy;
        /* 静止抖动（< 死区）与错点跳变（> 上限）都不外推：
         * 前者是"把噪声当速度"的元凶，后者是"把错点拖出去"的元凶。 */
        if (step2 < lo2 || step2 > hi2) {
            continue;
        }
        s_draw_frame.kp[i].x = cx + dx * k;
        s_draw_frame.kp[i].y = cy + dy * k;
    }
#else
    (void)now_ms;
#endif
    return 1u;
}

/* 每帧合成：用事件带来的配对帧（与骨架严格同一帧）-> 单遍写画布 ->
 * 叠加骨架 -> 一次 invalidate。没有配对帧时退化为纯色背景。 */
static void ui_render_video_and_pose(void)
{
    lv_obj_t *canvas = ui_Running_Canvas;
    uint8_t *buf = ui_Screen_Workout_Running_get_canvas_buf();
    const uint32_t stride = ui_Screen_Workout_Running_get_canvas_stride();
    if (canvas == NULL || buf == NULL || stride == 0u) {
        return;
    }
    s_draw_buf = buf;
    s_draw_stride = stride;

    /* 插帧活跃判定：最近一帧还在外推窗口内 → 骨架位置每个 LVGL 节拍都在变，
     * 此时不能用"内容签名"跳过重绘（否则插帧就白做了）。 */
    const uint32_t now_ms = lv_tick_get();
    uint8_t interp_active = 0u;
#if APP_CFG_POSE_INTERP_ENABLED
    if (s_has_frame != 0u && s_prev_valid != 0u &&
        (now_ms - s_last_rx_ms) <= APP_CFG_POSE_EXTRAP_MAX_MS) {
        interp_active = 1u;
    }
#endif

    const uint8_t idx = s_display_idx;
    if (interp_active == 0u && s_render_sig_valid != 0u &&
        s_video_frame_count == s_render_sig_count &&
        s_pose_seq == s_render_sig_pose_seq &&
        s_has_frame == s_render_sig_has_frame) {
        return; /* 内容未变化：画布保持上一帧，无需重绘 */
    }
    s_render_sig_valid = 1u;
    s_render_sig_count = s_video_frame_count;
    s_render_sig_pose_seq = s_pose_seq;
    s_render_sig_has_frame = s_has_frame;

    uint8_t have_video = 0u;
    if (idx < UI_FRAME_SLOTS && s_pose_frames[idx] != NULL &&
        s_frame_w[idx] > 0u && s_frame_h[idx] > 0u) {
        const int32_t sw = (int32_t)s_frame_w[idx];
        const int32_t sh = (int32_t)s_frame_h[idx];
        if (s_video_map_ready == 0u || sw != s_src_w || sh != s_src_h) {
            ui_video_update_map(sw, sh);
        }
        /* 优先进 PPA SRM 硬件等比缩放；不可用或失败时回退软件逐像素（202500 px/帧）。 */
        if (ui_video_blit_ppa(s_pose_frames[idx], sw, sh)) {
            s_video_ppa_cnt++;
        } else {
            ui_video_blit(s_pose_frames[idx], sw);
            s_video_sw_cnt++;
        }
        have_video = 1u;
    } else {
        ui_canvas_clear();
    }
    if (have_video != 0u) { s_video_ok++; } else { s_video_fail++; }

    if (s_has_frame != 0u && ui_pose_interp(now_ms) != 0u) {
        /* 画的是插值后的 s_draw_frame：与"最新一帧 + 速度外推"一致，
         * 但角度/评分仍用推理真值，互不影响。 */
        ui_workout_draw_pose(&s_draw_frame);
    }
    /* 只让画布区域失效，绝不整屏 invalidate。 */
    lv_obj_invalidate(canvas);
    s_canvas_redraws++;
    s_render_win++;

    /* 只在「有帧 / 无帧」状态切换时打一条，绝不刷屏。 */
    const uint8_t state = (have_video != 0u) ? 1u : 2u;
    if (s_video_logged != state) {
        s_video_logged = state;
        ESP_LOGI(TAG, "canvas preview: %s src=%ux%u view=%ux%u+%d,%d canvas=%ux%u "
                      "stride=%u frame=%u",
                 (have_video != 0u) ? "camera + pose (same frame)" : "no camera frame (plain background)",
                 (unsigned)s_src_w, (unsigned)s_src_h,
                 (unsigned)s_view_w, (unsigned)s_view_h, (int)s_view_x0, (int)s_view_y0,
                 (unsigned)APP_CFG_UI_CANVAS_W_PX, (unsigned)APP_CFG_UI_CANVAS_H_PX,
                 (unsigned)stride, (unsigned)s_video_frame_count);
    }
}

/* ------------------------------------------------------- 文本 diff 刷新 */

static const char *ui_phase_text(int32_t phase)
{
    switch (phase) {
    case POSE_PHASE_READY:            return UI_STR_PHASE_READY;
    case POSE_PHASE_DESCEND_OR_FLEX:  return UI_STR_PHASE_DESCEND;
    case POSE_PHASE_BOTTOM:           return UI_STR_PHASE_BOTTOM;
    case POSE_PHASE_ASCEND_OR_EXTEND: return UI_STR_PHASE_ASCEND;
    case POSE_PHASE_COMPLETE:         return UI_STR_PHASE_COMPLETE;
    case POSE_PHASE_HOLD:             return UI_STR_PHASE_HOLD;
    default:                          return UI_STR_PHASE_READY;
    }
}

static const char *ui_mode_text(int32_t mode)
{
    switch (mode) {
    case WORKOUT_SQUAT:  return UI_STR_SQUAT;
    case WORKOUT_PUSHUP: return UI_STR_PUSHUP;
    case WORKOUT_PLANK:  return UI_STR_PLANK;
    default:             return UI_STR_SQUAT;
    }
}

/* 9 类错误按优先级从高到低，同屏只显示 1 条。 */
static const char *ui_error_text(pose_error_t mask)
{
    if ((mask & POSE_ERR_KEYPOINT_LOST) != 0u)   return UI_STR_ERR_KEYPOINT_LOST;
    if ((mask & POSE_ERR_CAMERA_OFFSET) != 0u)   return UI_STR_ERR_CAMERA_OFFSET;
    if ((mask & POSE_ERR_KNEE_VALGUS) != 0u)     return UI_STR_ERR_KNEE_VALGUS;
    if ((mask & POSE_ERR_SAG) != 0u)             return UI_STR_ERR_SAG;
    if ((mask & POSE_ERR_HIP_RAISE) != 0u)       return UI_STR_ERR_HIP_RAISE;
    if ((mask & POSE_ERR_TRUNK_LEAN) != 0u)      return UI_STR_ERR_TRUNK_LEAN;
    if ((mask & POSE_ERR_RANGE_SHORT) != 0u)     return UI_STR_ERR_RANGE_SHORT;
    if ((mask & POSE_ERR_ASYMMETRY) != 0u)       return UI_STR_ERR_ASYMMETRY;
    if ((mask & POSE_ERR_ARM_ABDUCTION) != 0u)   return UI_STR_ERR_ARM_ABDUCTION;
    return UI_STR_NO_ERROR;
}

static void ui_update_label_if_changed(lv_obj_t *label, const char *fmt, uint32_t value)
{
    if (label == NULL) {
        return;
    }
    lv_label_set_text_fmt(label, fmt, (unsigned)value);
    s_label_updates++;
}

/* 浮点版：hold 用「秒 + 一位小数」显示，毫秒值在此换算成秒。 */
static void ui_update_label_float(lv_obj_t *label, const char *fmt, float value)
{
    if (label == NULL) {
        return;
    }
    lv_label_set_text_fmt(label, fmt, (double)value);
    s_label_updates++;
}

static void ui_accumulate_result(const eval_result_t *r)
{
    s_result.sample_count++;
    s_result.total_reps = r->rep_count;
    s_result.sum_overall += r->score_overall;
    s_result.sum_range += r->score_range;
    s_result.sum_alignment += r->score_alignment;
    s_result.sum_stability += r->score_stability;
    if (r->mode == WORKOUT_PLANK) {
        s_result.plank_sample_count++;
        s_result.plank_pass_sum += (uint32_t)(r->pass_ratio * 100.0f);
        if (r->hold_ms > s_result.plank_best_hold_ms) {
            s_result.plank_best_hold_ms = r->hold_ms;
        }
    }
}

/* ---- 训练页错误提示去抖（参数见 app_config.h 的 APP_CFG_UI_ERR_HINT_*）----
 *
 * 每个错误位一个分数：命中的帧 +RISE，未命中的帧 -DECAY（下限 0）。
 * 只显示分数最高、且 >= MIN_SCORE 的那一位；返回 0 表示显示"正常"。
 *
 * 为什么这样做，而不是"连续 N 帧相同才切换"：
 *   warn_mask 在 3~4 fps 下常常是 A/B 交替抖动，"连续相同"的计数会被不断打断，
 *   结果既切不过去也稳不住。分数法对交替抖动天然免疫：两个位的分值都在低位徘徊，
 *   谁都到不了阈值，界面就保持"正常/上一条"，只有真正持续存在的错误才能把分数推上去。
 */
static uint8_t      s_err_score[9];
static pose_error_t s_err_shown;

static pose_error_t ui_err_hint_debounce(pose_error_t raw)
{
    uint8_t best_i = 0u;
    uint8_t best_s = 0u;
    for (uint8_t i = 0u; i < 9u; ++i) {
        uint8_t v = s_err_score[i];
        if (v >= (uint8_t)APP_CFG_UI_ERR_HINT_DECAY) {
            v = (uint8_t)(v - (uint8_t)APP_CFG_UI_ERR_HINT_DECAY);
        } else {
            v = 0u;
        }
        if ((raw & (pose_error_t)(1u << i)) != 0u) {
            const uint16_t inc = (uint16_t)v + (uint16_t)APP_CFG_UI_ERR_HINT_RISE;
            v = (inc > 255u) ? 255u : (uint8_t)inc;
        }
        s_err_score[i] = v;
        if (v > best_s) {
            best_s = v;
            best_i = i;
        }
    }
    if (best_s >= (uint8_t)APP_CFG_UI_ERR_HINT_MIN_SCORE) {
        return (pose_error_t)(1u << best_i);
    }
    return 0u;
}

/* 把已确认的错误位映射成一条语音提示。
 *
 * 只在「训练页 + 已开始训练」时播：待开始/倒计时/暂停时念错误没有意义。
 * 优先级用 LOW，因此还会受 voice_prompt_play() 里 10 s / ≤2 次 的节流约束
 * （APP_CFG_VOICE_ERR_WINDOW_MS / _MAX_IN_WINDOW，开题报告原文要求）。
 * 顺序即优先级：一次只念一条，多个错误同时存在时念排在前面的。 */
static void ui_voice_for_error(pose_error_t mask)
{
    if (mask == 0u || s_on_running_page == 0u || s_paused != 0u || s_countdown_left != 0u) {
        return;
    }
    static const struct {
        pose_error_t   err;
        voice_prompt_t id;
    } map[] = {
        { POSE_ERR_KNEE_VALGUS, VOICE_PROMPT_KNEE },
        { POSE_ERR_SAG,         VOICE_PROMPT_HIP_SAG },
        { POSE_ERR_HIP_RAISE,   VOICE_PROMPT_HIP_PIKE },
        { POSE_ERR_RANGE_SHORT, VOICE_PROMPT_RANGE },
        { POSE_ERR_TRUNK_LEAN,  VOICE_PROMPT_TRUNK },
        { POSE_ERR_ASYMMETRY,   VOICE_PROMPT_ASYMMETRY },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        if ((mask & map[i].err) != 0u) {
            voice_prompt_play(map[i].id, VOICE_PRIO_LOW);
            return;
        }
    }
}

void ui_workout_render_eval(const eval_result_t *r)
{
    if (r == NULL) {
        return;
    }
    ui_accumulate_result(r);

    if (r->mode != s_state.mode) {
        s_state.mode = r->mode;
        lv_label_set_text(ui_Running_Mode_Value, ui_mode_text(r->mode));
        s_label_updates++;
    }
    if (r->phase != s_state.phase) {
        s_state.phase = r->phase;
        lv_label_set_text(ui_Running_Phase_Value, ui_phase_text(r->phase));
        s_label_updates++;
    }
    if (r->rep_count != s_state.rep_count) {
        s_state.rep_count = r->rep_count;
        ui_update_label_if_changed(ui_Running_Reps_Value, UI_STR_FMT_INT, r->rep_count);
    }
    /* 训练页显示「最近一次 rep」的分数（更直观）；结果页仍用平均分（ui_accumulate_result）。 */
    if (r->last_score_overall != s_state.score_overall) {
        s_state.score_overall = r->last_score_overall;
        ui_update_label_if_changed(ui_Running_Score_Value, UI_STR_FMT_SCORE, r->last_score_overall);
    }
    /* 左列三格：显示当前动作的关键关节角度；字段名随动作切换
     *   深蹲  膝角 / 左膝 / 右膝
     *   俯卧撑 肘角 / 左肘 / 右肘
     *   平板  共线 / 髋偏 / 躯干 */
    if (r->mode != s_ang_mode) {
        s_ang_mode = r->mode;
        const char *k1 = UI_STR_ANG_KNEE;
        const char *k2 = UI_STR_ANG_LKNEE;
        const char *k3 = UI_STR_ANG_RKNEE;
        if (r->mode == WORKOUT_PUSHUP) {
            k1 = UI_STR_ANG_ELBOW;
            k2 = UI_STR_ANG_LELBOW;
            k3 = UI_STR_ANG_RELBOW;
        } else if (r->mode == WORKOUT_PLANK) {
            k1 = UI_STR_ANG_COLLINEAR;
            k2 = UI_STR_ANG_HIPOFF;
            k3 = UI_STR_ANG_TRUNK;
        }
        if (ui_Running_Ang_Key1 != NULL) { lv_label_set_text(ui_Running_Ang_Key1, k1); }
        if (ui_Running_Ang_Key2 != NULL) { lv_label_set_text(ui_Running_Ang_Key2, k2); }
        if (ui_Running_Ang_Key3 != NULL) { lv_label_set_text(ui_Running_Ang_Key3, k3); }
        s_label_updates += 3u;
    }
    /* 角度取整后与缓存比较，避免每帧都 set_text */
    const uint32_t ang1 = (uint32_t)(r->ang_main_deg + 0.5f);
    const uint32_t ang2 = (uint32_t)(r->ang_left_deg + 0.5f);
    const uint32_t ang3 = (uint32_t)(r->ang_right_deg + 0.5f);
    if (ang1 != s_state.score_range) {
        s_state.score_range = (uint8_t)ang1;
        ui_update_label_float(ui_Running_Score_Range, UI_STR_FMT_DEG, r->ang_main_deg);
    }
    if (ang2 != s_state.score_alignment) {
        s_state.score_alignment = (uint8_t)ang2;
        ui_update_label_float(ui_Running_Score_Align, UI_STR_FMT_DEG, r->ang_left_deg);
    }
    if (ang3 != s_state.score_stability) {
        s_state.score_stability = (uint8_t)ang3;
        ui_update_label_float(ui_Running_Score_Stable, UI_STR_FMT_DEG, r->ang_right_deg);
    }
    if (r->hold_ms != s_state.hold_ms) {
        s_state.hold_ms = r->hold_ms;
        ui_update_label_float(ui_Running_Hold_Value, UI_STR_FMT_MS,
                              (float)r->hold_ms / 1000.0f);
    }
    const uint32_t pass_pct = (uint32_t)(r->pass_ratio * 100.0f);
    const uint32_t old_pct = (uint32_t)(s_state.pass_ratio * 100.0f);
    if (pass_pct != old_pct) {
        s_state.pass_ratio = r->pass_ratio;
        ui_update_label_if_changed(ui_Running_Pass_Value, UI_STR_FMT_PERCENT, pass_pct);
    }
    /* 提示行用 warn_mask（当前确认的错误），但先经过去抖：warn_mask 每帧都可能变，
     * 直接刷标签会闪到读不清（推理只有 3~4 fps）。
     * error_mask 仍是历史累计，参与评分/统计，不受去抖影响。 */
    {
        const pose_error_t hint = ui_err_hint_debounce(r->warn_mask);
        if (hint != s_err_shown) {
            s_err_shown = hint;
            lv_label_set_text(ui_Running_Error_Label, ui_error_text(hint));
            s_label_updates++;
            /* 同一处去抖结果也驱动语音：文字与播报永远一致，不会一个有一个没有。 */
            ui_voice_for_error(hint);
        }
    }
    /* 节奏：最近一次 rep 用时（毫秒），成熟健身 App 的 tempo 指标。 */
    if (ui_Running_Tempo_Value != NULL && r->rep_ms != s_prev_rep_ms) {
        s_prev_rep_ms = r->rep_ms;
        ui_update_label_float(ui_Running_Tempo_Value, UI_STR_FMT_MS,
                              (float)r->rep_ms / 1000.0f);
    }
    /* 说明：低置信度不再刷「置信度低」到提示行 ——
     * 它和真实动作错误抢同一行文本，而 3~4 fps 下几乎每帧都会触发，
     * 结果是提示行被它占满、真正要看的动作错误反而看不见。
     * low_confidence 仍参与 FSM 内部的稳定性判断，只是不再上屏。 */
}

/* ------------------------------------------------------------ 结果页 */

static uint32_t ui_avg(uint32_t sum)
{
    return (s_result.sample_count == 0u) ? 0u : (sum / s_result.sample_count);
}

static void ui_refresh_result_page(void)
{
    const uint32_t plank_pass = (s_result.plank_sample_count == 0u)
                                    ? 0u : (s_result.plank_pass_sum / s_result.plank_sample_count);
    ui_update_label_if_changed(ui_Result_Total_Value, UI_STR_FMT_INT, s_result.total_reps);
    ui_update_label_if_changed(ui_Result_Avg_Value, UI_STR_FMT_SCORE, ui_avg(s_result.sum_overall));
    ui_update_label_if_changed(ui_Result_Avg_Range, UI_STR_FMT_SCORE, ui_avg(s_result.sum_range));
    ui_update_label_if_changed(ui_Result_Avg_Align, UI_STR_FMT_SCORE, ui_avg(s_result.sum_alignment));
    ui_update_label_if_changed(ui_Result_Avg_Stable, UI_STR_FMT_SCORE, ui_avg(s_result.sum_stability));
    ui_update_label_if_changed(ui_Result_Plank_Pass, UI_STR_FMT_PERCENT, plank_pass);
    ui_update_label_float(ui_Result_Plank_Best, UI_STR_FMT_MS,
                          (float)s_result.plank_best_hold_ms / 1000.0f);
}

/* ------------------------------------------------------------ 页面 A */

uint32_t ui_workout_get_height_cm(void) { return s_height_cm; }
int32_t ui_workout_get_mode(void) { return s_mode; }

void ui_workout_adjust_height(int32_t delta_cm)
{
    int32_t next = (int32_t)s_height_cm + delta_cm;
    if (next < (int32_t)APP_CFG_UI_HEIGHT_MIN_CM) next = (int32_t)APP_CFG_UI_HEIGHT_MIN_CM;
    if (next > (int32_t)APP_CFG_UI_HEIGHT_MAX_CM) next = (int32_t)APP_CFG_UI_HEIGHT_MAX_CM;
    s_height_cm = (uint32_t)next;
    s_height_user_set = 1u;   /* 用户确实调整过身高，尺度标定可用真实输入 */
    ui_workout_refresh_select();
}

/* 选中态：橙色填充 + 橙色描边/辉光 + 深色文字，呼应咖啡机的 CTA 高亮。 */
static void ui_workout_style_mode_card(lv_obj_t *card, uint8_t selected)
{
    lv_obj_set_style_bg_color(card,
        lv_color_hex(selected ? APP_CFG_UI_SKIN_ACCENT : APP_CFG_UI_SKIN_PANEL), 0);
    lv_obj_set_style_border_color(card,
        lv_color_hex(selected ? APP_CFG_UI_SKIN_ACCENT : APP_CFG_UI_SKIN_BORDER), 0);
    lv_obj_set_style_border_width(card, selected ? 3 : 2, 0);
    lv_obj_set_style_shadow_color(card,
        lv_color_hex(selected ? APP_CFG_UI_SKIN_ACCENT : 0x000000u), 0);
    lv_obj_set_style_shadow_opa(card, selected ? 120 : 100, 0);
    lv_obj_t *lab = lv_obj_get_child(card, 0);
    if (lab != NULL) {
        lv_obj_set_style_text_color(lab,
            lv_color_hex(selected ? APP_CFG_UI_SKIN_HEADER : APP_CFG_UI_SKIN_TEXT), 0);
    }
}

void ui_workout_refresh_select(void)
{
    if (ui_Screen_Workout_Select == NULL) {
        return;
    }
    lv_label_set_text_fmt(ui_Select_Height_Value, UI_STR_FMT_CM, (unsigned)s_height_cm);
    lv_label_set_text(ui_Select_Card_Mark, ui_mode_text(s_mode));
    ui_workout_style_mode_card(ui_Select_Card_Squat,  (uint8_t)(s_mode == WORKOUT_SQUAT));
    ui_workout_style_mode_card(ui_Select_Card_Pushup, (uint8_t)(s_mode == WORKOUT_PUSHUP));
    ui_workout_style_mode_card(ui_Select_Card_Plank,  (uint8_t)(s_mode == WORKOUT_PLANK));
}

/* ------------------------------------------------------------ 页面切换 */
/* 不再依赖 SquareLine 的 ui_helpers.c：页面已由 ui_init() 全部创建，
 * 这里直接用 LVGL 9 的 lv_screen_load() 切换。 */
/* 画布顶层提示/倒计时显隐（定义在命令处理段，切页时需要提前声明） */
static void ui_show_waiting_hint(bool show);
static void ui_show_countdown(bool show, uint8_t sec);

static void ui_workout_switch_screen(lv_obj_t *screen)
{
    if (screen != NULL) {
        lv_screen_load(screen);
    }
}


/* 把训练页看板恢复成「全新一组」。
 * 只 memset(s_state) 是不够的：label 刷新依赖"值是否变化"，新组的 0 与 s_state 里的 0
 * 相等，于是上一组的次数/得分/时长会留在屏幕上（用户反馈的"上一项数据没清除"）。
 * 这里直接写 label，并把 s_state 对齐到显示值，保证后续第一次真实更新一定触发刷新。 */
static void ui_reset_running_labels(void)
{
    if (ui_Screen_Workout_Running == NULL) {
        return;
    }
    lv_label_set_text(ui_Running_Mode_Value, ui_mode_text(s_mode));
    lv_label_set_text(ui_Running_Phase_Value, ui_phase_text(POSE_PHASE_READY));
    lv_label_set_text_fmt(ui_Running_Reps_Value, UI_STR_FMT_INT, 0u);
    lv_label_set_text_fmt(ui_Running_Score_Value, UI_STR_FMT_SCORE, 100u);
    lv_label_set_text(ui_Running_Score_Range, "-");
    lv_label_set_text(ui_Running_Score_Align, "-");
    lv_label_set_text(ui_Running_Score_Stable, "-");
    /* 左列字段名按当前动作立即恢复（深蹲 膝角 / 俯卧撑 肘角 / 平板 共线） */
    if (ui_Running_Ang_Key1 != NULL) {
        const uint8_t is_push  = (uint8_t)(s_mode == WORKOUT_PUSHUP);
        const uint8_t is_plank = (uint8_t)(s_mode == WORKOUT_PLANK);
        lv_label_set_text(ui_Running_Ang_Key1,
                          is_push ? UI_STR_ANG_ELBOW : (is_plank ? UI_STR_ANG_COLLINEAR : UI_STR_ANG_KNEE));
        lv_label_set_text(ui_Running_Ang_Key2,
                          is_push ? UI_STR_ANG_LELBOW : (is_plank ? UI_STR_ANG_HIPOFF : UI_STR_ANG_LKNEE));
        lv_label_set_text(ui_Running_Ang_Key3,
                          is_push ? UI_STR_ANG_RELBOW : (is_plank ? UI_STR_ANG_TRUNK : UI_STR_ANG_RKNEE));
    }
    lv_label_set_text_fmt(ui_Running_Time_Value, UI_STR_FMT_TIME, 0u);
    lv_label_set_text_fmt(ui_Running_Hold_Value, UI_STR_FMT_MS, 0.0);
    lv_label_set_text_fmt(ui_Running_Pass_Value, UI_STR_FMT_PERCENT, 0u);
    lv_label_set_text(ui_Running_Error_Label, UI_STR_NO_ERROR);
    /* 错误提示去抖状态一起复位：换动作 / 开新一组时不带着上一组的残留分值，
     * 否则清空的瞬间可能因为旧分值仍高于阈值而过一会儿又冒出来。 */
    memset(s_err_score, 0, sizeof(s_err_score));
    s_err_shown = 0u;
    if (ui_Running_Tempo_Value != NULL) {
        lv_label_set_text_fmt(ui_Running_Tempo_Value, UI_STR_FMT_MS, 0.0);
    }
    s_prev_rep_ms = 0u;

    s_state.mode = s_mode;
    s_state.phase = POSE_PHASE_READY;
    s_state.rep_count = 0u;
    s_state.hold_ms = 0u;
    s_state.pass_ratio = 0.0f;
    s_state.error_mask = 0u;
    s_state.score_overall = 100u;
    /* 左列三格显示角度：255 表示"待更新"（角度范围 0~180） */
    s_state.score_range = 255u;
    s_state.score_alignment = 255u;
    s_state.score_stability = 255u;
    s_ang_mode = -1;              /* 强制下次 eval 重新设置字段名 */
    s_state.low_confidence = 0u;
}

void ui_workout_show_select(void)
{
    ui_workout_switch_screen(ui_Screen_Workout_Select);
    s_on_running_page = 0u;
    s_on_result_page = 0u;
    s_countdown_left = 0u;
    ui_show_waiting_hint(false);
    ui_show_countdown(false, 0u);
    ui_workout_refresh_select();
}

/* 俯卧撑/平板的方向提示：进训练页时按模式设置一次（深蹲隐藏）。
 * 文案跟随 APP_CFG_POSE_ROT90_CLOCKWISE：顺时针=头朝左，逆时针=头朝右。 */
static void ui_show_dir_hint(void)
{
    if (ui_Running_Dir_Hint == NULL) {
        return;
    }
#if APP_CFG_POSE_ROT90_ENABLE
    if (s_mode == WORKOUT_PUSHUP || s_mode == WORKOUT_PLANK) {
#if APP_CFG_POSE_ROT90_CLOCKWISE
        lv_label_set_text(ui_Running_Dir_Hint, UI_STR_DIR_HEAD_LEFT);
#else
        lv_label_set_text(ui_Running_Dir_Hint, UI_STR_DIR_HEAD_RIGHT);
#endif
        lv_obj_clear_flag(ui_Running_Dir_Hint, LV_OBJ_FLAG_HIDDEN);
        return;
    }
#endif
    lv_obj_add_flag(ui_Running_Dir_Hint, LV_OBJ_FLAG_HIDDEN);
}

void ui_workout_show_running(void)
{
    ui_workout_switch_screen(ui_Screen_Workout_Running);
    s_on_running_page = 1u;
    s_on_result_page = 0u;
    /* 切换页面后清掉上一组的骨架与配对帧，避免旧骨架闪一下。 */
    memset(s_state.kp_x, 0, sizeof(s_state.kp_x));
    memset(s_state.kp_y, 0, sizeof(s_state.kp_y));
    memset(s_state.kp_valid, 0, sizeof(s_state.kp_valid));
    s_has_frame = 0u;
    s_display_idx = UI_NO_FRAME_IDX;
    s_render_sig_valid = 0u; /* 进页强制重绘一次 */
    /* 上一组的次数/得分/时长/节奏全部清空（否则会带着旧数据进新一组）。 */
    ui_reset_running_labels();
    /* 俯卧撑/平板显示"请头朝左/右侧卧"，深蹲隐藏。 */
    ui_show_dir_hint();
}

void ui_workout_show_result(void)
{
    ui_workout_switch_screen(ui_Screen_Workout_Result);
    /* 结果页控件在 init 中创建，init 之后才能填数值。 */
    ui_refresh_result_page();
    s_on_running_page = 0u;
    s_on_result_page = 1u;
    s_countdown_left = 0u;
    ui_show_waiting_hint(false);
    ui_show_countdown(false, 0u);
}

/* ------------------------------------------------------------ 命令处理（仅 ui_task） */

static void ui_reset_result(void)
{
    memset(&s_result, 0, sizeof(s_result));
    memset(&s_state, 0, sizeof(s_state));
}

/* 用当前模式与用户身高重建评估管线（滤波历史、FSM、尺度标定全部复位）。 */
static void ui_reset_eval(void)
{
    pose_eval_config_t cfg = {
        .mode = s_mode,
        .height_cm = (float)s_height_cm,
        .height_user_set = s_height_user_set,
        .kp_score_min = 0.0f,   /* 0 = 用 app_config.h 门限；消融实验在此传 0.2/0.4 */
    };
    pose_eval_init(&s_eval, s_mode, &cfg);
    s_scale_warn_logged = 0u;
}

/* 画布顶层提示/倒计时显隐（只在 ui_task 内调用）。 */
static void ui_show_waiting_hint(bool show)
{
    if (ui_Running_Hint_Label == NULL) {
        return;
    }
    if (show) {
        lv_obj_clear_flag(ui_Running_Hint_Label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ui_Running_Hint_Label, LV_OBJ_FLAG_HIDDEN);
    }
}

static void ui_show_countdown(bool show, uint8_t sec)
{
    if (ui_Running_Countdown_Label == NULL) {
        return;
    }
    if (show) {
        lv_label_set_text_fmt(ui_Running_Countdown_Label, "%u", (unsigned)sec);
        lv_obj_clear_flag(ui_Running_Countdown_Label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ui_Running_Countdown_Label, LV_OBJ_FLAG_HIDDEN);
    }
}

/* 真正开始一次训练：重置结果/数据源/评估，解除暂停，训练计时从零。
 * 「倒计时结束」走这里；进入训练页只停在数据就绪态，不直接开始。 */
static void ui_begin_training(void)
{
    ui_reset_result();
    /* ui_reset_result() 只清了缓存，label 上还是上一组的数字 → 这里同步清屏。 */
    ui_reset_running_labels();
    mock_pose_source_init(&s_mock, s_mode);
    ui_reset_eval();
    s_train_ms = 0u;
    s_last_train_tick_ms = lv_tick_get();
    s_time_shown = 0u;
    s_countdown_left = 0u;
    s_paused = 0u;
    ui_show_waiting_hint(false);
    ui_show_countdown(false, 0u);
    ui_update_label_if_changed(ui_Running_Time_Value, UI_STR_FMT_TIME, 0u);
    /* 倒计时结束、正式开始：播「开始训练」。 */
    voice_prompt_play(VOICE_PROMPT_START, VOICE_PRIO_MID);
}

static void handle_command(sys_event_t evt, int32_t value)
{
    switch (evt) {
    case EVT_MODE_CHANGED:
        s_mode = value;
        ui_workout_refresh_select();
        /* 立刻按新模式重建评估管线：否则会出现"选了俯卧撑/平板，FSM 还在跑深蹲"
         * （尤其触摸点不动、只能靠按键或自动流程切模式时）。 */
        ui_reset_eval();
        break;
    case EVT_CMD_START:
    case EVT_CMD_REPEAT_DEMO:
        /* 进入训练页默认暂停，等用户点 start 再倒计时；不立即开始训练。 */
        ui_workout_show_running();
        s_paused = 1u;
        s_train_ms = 0u;
        s_time_shown = 0u;
        s_countdown_left = 0u;
        ui_show_waiting_hint(true);
        ui_show_countdown(false, 0u);
        ui_update_label_if_changed(ui_Running_Time_Value, UI_STR_FMT_TIME, 0u);
        break;
    case EVT_CMD_START_COUNTDOWN:
        /* 训练页「开始」：提示消失 -> 大字 3/2/1 -> 正式开始，期间不评估、不计时。 */
        if (s_on_running_page == 0u) {
            ui_workout_show_running();
        }
        s_paused = 1u;
        s_train_ms = 0u;
        s_time_shown = 0u;
        s_countdown_left = APP_CFG_UI_COUNTDOWN_SEC;
        s_countdown_tick_ms = lv_tick_get();
        ui_show_waiting_hint(false);
        ui_show_countdown(true, s_countdown_left);
        /* 3-2-1 倒计时开始：播「三，二，一」（素材本身约 2.2 s，正好铺满倒计时）。 */
        voice_prompt_play(VOICE_PROMPT_COUNTDOWN, VOICE_PRIO_MID);
        break;
    case EVT_CMD_PAUSE: {
        /* 只在「进入暂停」时播「已暂停」；恢复不播，免得每次继续都念一遍。 */
        const uint8_t was_paused = s_paused;
        s_paused = (uint8_t)(s_paused == 0u ? 1u : 0u);
        /* 恢复时重置计时基准，暂停期间的时间不计入训练时长。 */
        s_last_train_tick_ms = lv_tick_get();
        if (was_paused == 0u && s_paused != 0u) {
            voice_prompt_play(VOICE_PROMPT_PAUSED, VOICE_PRIO_MID);
        }
        break;
    }
    case EVT_CMD_END:
        s_paused = 1u;
        ui_workout_show_result();
        break;
    case EVT_CMD_SWITCH_MODE:
    case EVT_CMD_SHOW_RESULT:
        s_paused = 1u;
        ui_workout_show_select();
        break;
    case EVT_CMD_ADJUST_HEIGHT:
        /* ADC 按键长按 VOL± ：只允许在选择页调身高（训练中改身高会打断尺度标定）。
         * value 是 ±cm 步长，由 handle_command 在 ui_task 里落地到控件。 */
        if (s_on_running_page == 0u && s_on_result_page == 0u && value != 0) {
            ui_workout_adjust_height(value);
        }
        break;
    case EVT_SET_COMPLETE:
        ui_refresh_result_page();
        break;
    case EVT_REP_COUNTED:
        /* 完成一次动作、当前没有已确认的错误 → 鼓励一句「很好」。
         * 受低优先级节流（1.5 s 去抖 + 10 s 内 ≤2 次）约束，不会每个 rep 都念。 */
        if (s_err_shown == 0u) {
            voice_prompt_play(VOICE_PROMPT_GOOD, VOICE_PRIO_LOW);
        }
        break;
    default:
        break;
    }
}

/* 统一输入入口：任何来源都只投递事件，不在非 ui_task 上下文操作控件。 */
void ui_workout_dispatch(sys_event_t evt, int32_t value)
{
    if (s_bus == NULL) {
        return;
    }
    app_event_t out = {
        .type = (int32_t)evt,
        .seq = 0u,
        .timestamp_ms = 0u,
        .value = value,
        .frame = NULL,
    };
    (void)app_events_send(s_bus, &out, APP_CFG_UI_EVENT_RECV_TIMEOUT_MS);
}

void ui_workout_on_hw_button(int button_index, int button_event)
{
    /* 长按：选择页调身高。
     * 单击已被"切换动作"占用，所以身高复用同一对键的长按，两套操作不打架。
     * 按键回调运行在按键任务里，这里只投递事件，绝不触碰 LVGL。 */
    if (button_event == BUTTON_LONG_PRESS_START) {
        if (button_index == BSP_BUTTON_VOLUP) {
            ui_workout_dispatch(EVT_CMD_ADJUST_HEIGHT, 1);    /* +5 cm */
        } else if (button_index == BSP_BUTTON_VOLDOWN) {
            ui_workout_dispatch(EVT_CMD_ADJUST_HEIGHT, -1);   /* -5 cm */
        }
        return;
    }

    if (button_event != BUTTON_SINGLE_CLICK) {
        return;
    }

    switch (button_index) {
    case BSP_BUTTON_VOLUP: {  /* 上：在三个动作间循环，仍是标准 sys_event_t */
        if (s_on_running_page != 0u || s_on_result_page != 0u) {
            break;            /* 训练/结果页不改动作，避免误触把评估管线重建掉 */
        }
        int32_t next = s_mode - 1;
        if (next < WORKOUT_SQUAT) next = WORKOUT_PLANK;
        ui_workout_dispatch(EVT_MODE_CHANGED, next);
        break;
    }
    case BSP_BUTTON_VOLDOWN: { /* 下：反向循环 */
        if (s_on_running_page != 0u || s_on_result_page != 0u) {
            break;
        }
        int32_t next = s_mode + 1;
        if (next > WORKOUT_PLANK) next = WORKOUT_SQUAT;
        ui_workout_dispatch(EVT_MODE_CHANGED, next);
        break;
    }
    case BSP_BUTTON_MODE:
        if (s_on_running_page != 0u) {
            if (s_paused == 0u) {
                /* 正在训练 -> 暂停。 */
                ui_workout_dispatch(EVT_CMD_PAUSE, 0);
            } else if (s_train_ms == 0u) {
                /* 还没开始过（待开始态）：走 3-2-1 倒计时，与触摸"开始"一致。
                 * 旧版这里直接发 PAUSE，会跳过倒计时。 */
                ui_workout_dispatch(EVT_CMD_START_COUNTDOWN, 0);
            } else {
                /* 训练中途暂停后再按：直接继续。
                 * 注意不能走 START_COUNTDOWN —— 它会把 s_train_ms 清零，
                 * 已经练了多久就丢了。 */
                ui_workout_dispatch(EVT_CMD_PAUSE, 0);
            }
        } else {
            /* 选择页：进入训练页（停在待开始态）；
             * 结果页：再来一组（同样回到待开始态，再按一次 MODE 走倒计时）。 */
            ui_workout_dispatch(EVT_CMD_START, 0);
        }
        break;
    case BSP_BUTTON_SET:      /* 返回：训练页结束看结果；其它页回选择页 */
        ui_workout_dispatch(s_on_running_page != 0u ? EVT_CMD_END : EVT_CMD_SWITCH_MODE, 0);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------ 状态栏与统计日志 */

/* 顶部状态单行的上一帧缓存：只在值变化时 set_text。仅 fps / person 两项。 */
static uint32_t s_prev_fps;
static uint32_t s_prev_person_q;   /* person 分数放大 100 存整数，含两位小数 */

static void ui_refresh_status_bar(void)
{
    if (ui_Running_Fps_Value != NULL && s_disp_fps != s_prev_fps) {
        s_prev_fps = s_disp_fps;
        ui_update_label_if_changed(ui_Running_Fps_Value, UI_STR_FMT_INT, s_disp_fps);
    }
    /* 骨架帧率单独一个数值：推理/骨架链路的真实更新率。 */
    if (ui_Running_PoseFps_Value != NULL && s_pose_fps != s_prev_pose_fps) {
        s_prev_pose_fps = s_pose_fps;
        ui_update_label_if_changed(ui_Running_PoseFps_Value, UI_STR_FMT_INT, s_pose_fps);
    }
    /* person 分数用 %u.%02u 拼成一个整数缓存，避免浮点比较。 */
    const uint32_t person_q = (uint32_t)(s_last_box_score * 100.0f + 0.5f);
    if (ui_Running_Person_Value != NULL && person_q != s_prev_person_q) {
        s_prev_person_q = person_q;
        lv_label_set_text_fmt(ui_Running_Person_Value, "%u.%02u",
                              (unsigned)(person_q / 100u), (unsigned)(person_q % 100u));
        s_label_updates++;
    }
}

static void ui_log_refresh_stats(uint32_t now_ms)
{
    /* 状态栏按 1 s 刷新（UI 观感），与串口日志周期解耦；
     * fps 计数每秒清零，保证显示的是真实的每秒帧数。 */
    if (now_ms - s_last_status_tick >= 1000u) {
        s_last_status_tick = now_ms;
        /* 每秒统计真实新帧数（采集任务成功取帧的增量）作为状态栏 fps。 */
        const uint32_t frames = s_video_frame_count - s_prev_frame_count;
        s_prev_frame_count = s_video_frame_count;
        s_disp_fps = frames;
        const uint32_t poses = s_pose_produced - s_prev_pose_produced;
        s_prev_pose_produced = s_pose_produced;
        s_pose_fps = poses;
        ui_refresh_status_bar();
        s_canvas_redraws = 0u;
        s_label_updates = 0u;
    }

    /* 串口诊断：低频、单行、只留模型与链路健康度。
     * 内存/分区等资源数值由 device_usage 的 3 行汇总负责，不在这里重复刷屏。
     * hit/miss/video/evt 为 APP_CFG_UI_REFRESH_LOG_MS 周期内的累计值。 */
    if (now_ms - s_last_log_tick < APP_CFG_UI_REFRESH_LOG_MS) {
        return;
    }
    s_last_log_tick = now_ms;
    const float score = s_last_box_score;
    const uint32_t score_i = (uint32_t)score;
    const uint32_t score_f = ((uint32_t)(score * 100.0f + 0.5f)) % 100u;
    /* 真实帧率 = 日志窗口内采集成功的新帧数 / 窗口秒数（与状态栏的 1 s 口径独立）。 */
    const uint32_t win_s = (APP_CFG_UI_REFRESH_LOG_MS >= 1000u)
                               ? (APP_CFG_UI_REFRESH_LOG_MS / 1000u) : 1u;
    const uint32_t frames_win = s_video_frame_count - s_log_prev_frames;
    s_log_prev_frames = s_video_frame_count;
    const uint32_t fps_x10 = (frames_win * 10u) / win_s;
    ESP_LOGI(TAG, "[pose] mode=%d reps=%u model=%u hit=%u miss=%u box=%u.%02u kp=%u infer=%ums(pre=%u net=%u post=%u) "
                  "fps=%u.%u draw=%u ppa=%u sw=%u video=%u/%u evt=%u "
                  "net(min/avg/max)=%u/%u/%u n=%u",
             (int)s_mode, (unsigned)s_state.rep_count,
             (unsigned)s_model_ready,
             (unsigned)s_model_ok_cnt, (unsigned)s_model_none_cnt,
             (unsigned)score_i, (unsigned)score_f,
             (unsigned)s_last_valid_kp, (unsigned)s_last_infer_ms,
             (unsigned)s_last_pre_ms, (unsigned)s_last_net_ms, (unsigned)s_last_post_ms,
             (unsigned)(fps_x10 / 10u), (unsigned)(fps_x10 % 10u),
             (unsigned)s_render_win, (unsigned)s_video_ppa_cnt, (unsigned)s_video_sw_cnt,
             (unsigned)s_video_ok, (unsigned)s_video_fail,
             (unsigned)s_frame_events,
             /* net 窗口统计（min/avg/max/n）：min 反映最好的情况，
              * max 反映总线最拥挤的时候，二者之差就是 PSRAM 争用的抖动幅度。 */
             (unsigned)((s_net_win_n > 0u) ? s_net_win_min : 0u),
             (unsigned)((s_net_win_n > 0u) ? (s_net_win_sum / s_net_win_n) : 0u),
             (unsigned)s_net_win_max,
             (unsigned)s_net_win_n);
    /* 正常 net ≈ 270 ms（3~4 fps）。持续 >1 s 说明权重访问路径变慢
     * （PSRAM 降频 / cache 失效），此时画面正常但骨架几乎不更新、无法计数。
     * 注意：日志必须保持 ASCII —— 串口终端按 GBK 解码，中文会显示成 ?????。 */
    if (s_last_net_ms > 1000u) {
        ESP_LOGW(TAG, "[pose] WARN net=%ums is abnormal (normal ~270ms): "
                      "PSRAM/cache degraded, skeleton <1fps; power-cycle before training",
                 (unsigned)s_last_net_ms);
    }
    s_video_ok = 0u;
    s_video_fail = 0u;
    s_frame_events = 0u;
    s_model_ok_cnt = 0u;
    s_model_none_cnt = 0u;
    s_render_win = 0u;
    s_video_ppa_cnt = 0u;
    s_video_sw_cnt = 0u;
    /* net 统计窗口清零（下一次日志重新累计） */
    s_net_win_n = 0u;
    s_net_win_sum = 0u;
    s_net_win_min = 0xFFFFFFFFu;
    s_net_win_max = 0u;
}

/* ------------------------------------------------------------ 事件泵（ui_task） */

static void ui_timer_cb(lv_timer_t *timer)
{
    (void)timer;
#if APP_CFG_UI_AUTOSTART_TRAINING
    /* 实测用自动开始：必须在 LVGL 上下文（本定时器）里切页，不能在 main 任务里
     * 直接 lv_screen_load()，否则 LVGL 线程会卡死（draw=0、采集不发布帧）。 */
    if (s_autostart_pending != 0u) {
        s_autostart_pending = 0u;
        ui_workout_show_running();
        s_paused = 0u;
        s_countdown_left = 0u;
        s_train_ms = 0u;
        s_last_train_tick_ms = lv_tick_get();
        ui_show_waiting_hint(false);
        ESP_LOGW(TAG, "AUTOSTART: training started automatically (measurement build)");
    }
#endif
    if (s_bus == NULL) {
        return;
    }

    /* 非阻塞 drain：队列积压时「最新帧优先」，只保留最后一组指针。 */
    const pose_frame_t *latest_frame = NULL;
    const eval_result_t *latest_eval = NULL;
    app_event_t evt;
    uint32_t drained = 0u;
    while (drained < DRAIN_MAX_EVENTS &&
           app_events_receive(s_bus, &evt, APP_CFG_UI_EVENT_RECV_TIMEOUT_MS) == APP_EVENTS_OK) {
        drained++;
        switch (evt.type) {
        case EVT_FRAME_READY:
            if (evt.frame != NULL) {
                latest_frame = (const pose_frame_t *)evt.frame;
                /* 帧槽由采集任务发布（s_display_idx），这里不再用推理任务里的旧索引
                 * 回写，否则画面会被拉回上一帧、与采集侧抢同一个槽。 */
            }
            break;
        case EVT_REP_COUNTED:
        case EVT_ERROR_DETECTED:
        case EVT_POSTURE_WARN:
        case EVT_SET_COMPLETE:
            if (evt.frame != NULL) latest_eval = (const eval_result_t *)evt.frame;
            handle_command((sys_event_t)evt.type, evt.value);
            break;
        case EVT_MODE_CHANGED:
        case EVT_CMD_START:
        case EVT_CMD_PAUSE:
        case EVT_CMD_END:
        case EVT_CMD_SWITCH_MODE:
        case EVT_CMD_REPEAT_DEMO:
        case EVT_CMD_SHOW_RESULT:
        case EVT_CMD_START_COUNTDOWN:
        /* 按键长按调身高也必须在这里放行，否则事件投进总线后落到 default 被丢弃
         * （handle_command 里虽然写了 case，但根本走不到）。2026-11-26 修。 */
        case EVT_CMD_ADJUST_HEIGHT:
            handle_command((sys_event_t)evt.type, evt.value);
            break;
        default:
            break;
        }
    }

    /* 3 秒倒计时：大字每秒递减，倒计时期间保持暂停；归零时正式开始训练。 */
    if (s_countdown_left != 0u) {
        const uint32_t elapsed = lv_tick_get() - s_countdown_tick_ms;
        const uint32_t sec = elapsed / 1000u;
        if (sec >= APP_CFG_UI_COUNTDOWN_SEC) {
            ui_begin_training();          /* 内部清零倒计时、隐藏大字、解除暂停 */
        } else {
            const uint8_t left = (uint8_t)(APP_CFG_UI_COUNTDOWN_SEC - sec);
            if (left != s_countdown_left) {
                s_countdown_left = left;
                ui_show_countdown(true, left);
            }
        }
    }

    /* 训练计时：只在训练页、未暂停、且倒计时已结束时累加，从 0 开始。
     * 用 tick 差值而非固定周期，掉帧时也不丢时间。 */
    if (s_on_running_page != 0u && s_paused == 0u && s_countdown_left == 0u) {
        const uint32_t now = lv_tick_get();
        const uint32_t dt = now - s_last_train_tick_ms;
        s_last_train_tick_ms = now;
        s_train_ms += dt;
        const uint32_t sec = s_train_ms / 1000u;
        if (sec != s_time_shown) {
            s_time_shown = sec;
            ui_update_label_if_changed(ui_Running_Time_Value, UI_STR_FMT_TIME, sec);
        }
    }

    if (s_on_running_page != 0u) {
        /* 运动页自己画视频：关掉工厂主屏那个不可见画布的预览渲染，
         * 否则 camera task 以 24 fps 抢 LVGL 锁并反复 invalidate，画面会闪。
         * 暂停/倒计时也继续显示画面，让用户能看到视频和顶层提示/大字，
         * 只是暂停时不消费评估数据（骨架保持最后一帧）。 */
        if (s_preview_off == 0u) {
            pose_source_set_preview(0u);
            s_preview_off = 1u;
        }
        if (s_paused == 0u && latest_frame != NULL) {
            s_frame_events++;
            ui_workout_render_frame(latest_frame);
        }
        if (s_paused == 0u && latest_eval != NULL) {
            ui_workout_render_eval(latest_eval);
        }
        ui_render_video_and_pose();
    } else {
        /* 选择页/结果页：工厂主屏不可达，其画布预览保持关闭（见 ui_workout_init），
         * 不再恢复，避免 24fps 向无人显示的画布做逐像素转换并抢 LVGL 锁。 */
    }
    ui_log_refresh_stats(lv_tick_get());
}

/* ------------------------------------------------------------ mock 任务 */

/*
 * 第 2 段生产者：帧源目前仍是确定性合成序列（模型接入的未决项见交付说明），
 * 但评估结果已全部来自真实纯 C 管线 pose_eval（filter -> features -> fsm -> rules），
 * 不再使用任何演示分数。将来把 mock_pose_source_next() 换成模型推理输出即可，
 * UI 页面与评估核心都不需要改动——这正是 app_events 生产者侧的替换点。
 *
 * 事件约定沿用第 1 段契约：EVT_FRAME_READY 携带 pose_frame_t*，
 * EVT_POSTURE_WARN / EVT_ERROR_DETECTED / EVT_REP_COUNTED / EVT_SET_COMPLETE
 * 携带 eval_result_t*。每帧发一条 EVT_POSTURE_WARN 作为结果刷新载体，
 * 新错误与完成计数再额外发对应事件。
 */
/* 采集任务：只做「取最新帧 -> 发布帧槽」，固定 15 fps 节拍。
 * 与推理任务解耦后，画面帧率不再被单帧 235 ms 的模型前向拖住。 */
static void ui_video_grab_task(void *arg)
{
    (void)arg;
    TickType_t next = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(1000u / APP_CFG_UI_VIDEO_FPS);
    while (s_mock_running != 0u) {
        if (s_on_running_page == 0u) {
            vTaskDelay(pdMS_TO_TICKS(50));
            next = xTaskGetTickCount();   /* 离开训练页后重置节拍，避免补帧突刺 */
            continue;
        }
        const uint8_t g = s_grab_idx;
        uint16_t w = 0u, h = 0u;
        if (g < UI_FRAME_SLOTS && s_pose_frames[g] != NULL &&
            pose_source_copy_frame(s_pose_frames[g], APP_CFG_CAMERA_SNAPSHOT_BYTES, &w, &h) != 0u &&
            w > 0u && h > 0u) {
            s_frame_w[g] = w;
            s_frame_h[g] = h;
            __sync_synchronize();            /* 缓冲内容与尺寸先落地，再发布槽号 */
            s_display_idx = g;
            s_video_frame_count++;
            s_grab_idx = (uint8_t)((g + 1u) % UI_FRAME_SLOTS);
        }
        vTaskDelayUntil(&next, period);
    }
    s_grab_task = NULL;
    vTaskDelete(NULL);
}

/* 推理侧节拍：vTaskDelayUntil 在「本帧耗时 > 周期」时立即返回、不会阻塞，
 * 而单帧前向要 ~235 ms（周期只有 66 ms），于是 core1 的 idle 任务被饿死，
 * task_wdt（5 s，CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1=y）就会打印 CPU1 寄存器
 * ——现象就是训练页画面每 5 s 闪一下。这里在超期时主动让出 1 tick。
 * 代价：每轮 +10 ms（4.2 -> 4.1 fps），换来 core1 上其它任务能正常调度。 */
static inline void ui_infer_delay(TickType_t *next, TickType_t period)
{
    vTaskDelayUntil(next, period);
    if ((int32_t)(xTaskGetTickCount() - *next) >= 0) {
        vTaskDelay(1);
        *next = xTaskGetTickCount();
    }
}

/* ---------------- 俯卧撑/平板：推理输入旋转 90° ----------------
 *
 * 动机：YOLO11n-pose 对方位敏感，人"横躺"时命中率明显下降，而俯卧撑/平板
 * 支撑时人体本来就是横的。把**推理输入**转 90° 后模型看到的是"竖着的人"，
 * 识别率恢复；模型输出的关键点再反变换回原图坐标，所以：
 *   - 视频预览不旋转（用户看到的仍是正常横卧画面）
 *   - 骨架画在原图坐标系（不会"扭着"）
 *   - pose_eval / 角度 / 评分逻辑完全不动
 * 深蹲（WORKOUT_SQUAT）完全不经过这里，行为与改动前一致。
 */
static inline uint8_t ui_pose_need_rot90(void)
{
#if APP_CFG_POSE_ROT90_ENABLE
    return (uint8_t)((s_mode == WORKOUT_PUSHUP || s_mode == WORKOUT_PLANK) ? 1u : 0u);
#else
    return 0u;
#endif
}

/* RGB565 旋转 90°：src 为 w×h，dst 为 h×w。cw=1 顺时针、0 逆时针。
 * 正变换（cw）：x' = h-1-y, y' = x
 * 正变换（ccw）：x' = y,    y' = w-1-x */
static void ui_rot90_rgb565(const uint8_t *src, uint8_t *dst,
                            uint16_t w, uint16_t h, uint8_t cw)
{
    const uint16_t *s = (const uint16_t *)src;
    uint16_t *d = (uint16_t *)dst;
    for (uint16_t y = 0u; y < h; ++y) {
        const uint16_t *row = s + (size_t)y * w;
        for (uint16_t x = 0u; x < w; ++x) {
            uint16_t dx, dy;
            if (cw != 0u) {
                dx = (uint16_t)(h - 1u - y);
                dy = x;
            } else {
                dx = y;
                dy = (uint16_t)(w - 1u - x);
            }
            d[(size_t)dy * h + dx] = row[x];
        }
    }
}

/* 把模型输出的关键点从"旋转后坐标系"反变换回原图坐标系。
 * cw 的反变换：x = y', y = h-1-x'
 * ccw 的反变换：x = w-1-y', y = x' */
static void ui_unrotate_kp(pose_frame_t *f, uint16_t w, uint16_t h, uint8_t cw)
{
    for (uint32_t i = 0u; i < (uint32_t)APP_KP_COUNT; ++i) {
        const float xr = f->kp[i].x;
        const float yr = f->kp[i].y;
        if (cw != 0u) {
            f->kp[i].x = yr;
            f->kp[i].y = (float)(h - 1u) - xr;
        } else {
            f->kp[i].x = (float)(w - 1u) - yr;
            f->kp[i].y = xr;
        }
    }
}

static void ui_pose_source_task(void *arg)
{
    (void)arg;
    TickType_t next = xTaskGetTickCount();
    /* 节拍按「15 fps 上限」= 66 ms 调度：单帧前向 235 ms 时不额外等待，
     * 帧率由推理耗时决定，而不是原来的「耗时 + 固定 100 ms 延时」。 */
    const TickType_t period = pdMS_TO_TICKS(1000u / APP_CFG_UI_VIDEO_FPS);
    while (s_mock_running != 0u) {
        if (s_paused != 0u || s_bus == NULL) {
            vTaskDelay(pdMS_TO_TICKS(APP_CFG_MOCK_FRAME_INTERVAL_MS));
            next = xTaskGetTickCount();
            continue;
        }
        const uint8_t idx = s_packet_toggle;
        s_packet_toggle = (uint8_t)((s_packet_toggle + 1u) % UI_PACKET_SLOTS);
        ui_workout_packet_t *pkt = &s_packets[idx];

        /* 把采集任务最新发布的那一帧拷进推理私有缓冲：前向要跑 ~235 ms，
         * 期间采集任务还会继续覆盖其它槽，拷贝后两边彻底隔离。 */
        uint16_t frame_w = 0u, frame_h = 0u;
        uint8_t have_frame = 0u;
        /* 真正送进模型的缓冲与尺寸：深蹲用 s_infer_buf，俯卧撑/平板用旋转后的 s_rot_buf。 */
        const uint8_t *infer_src = s_infer_buf;
        uint16_t infer_w = 0u, infer_h = 0u;
        uint8_t need_rot = 0u;
        const uint8_t src_idx = s_display_idx;
        if (src_idx < UI_FRAME_SLOTS && s_pose_frames[src_idx] != NULL && s_infer_buf != NULL) {
            frame_w = s_frame_w[src_idx];
            frame_h = s_frame_h[src_idx];
            const size_t frame_bytes = (size_t)frame_w * (size_t)frame_h * 2u;
            if (frame_w > 0u && frame_h > 0u && frame_bytes <= APP_CFG_CAMERA_SNAPSHOT_BYTES) {
                memcpy(s_infer_buf, s_pose_frames[src_idx], frame_bytes);
                have_frame = 1u;
                infer_w = frame_w;
                infer_h = frame_h;
                /* 俯卧撑/平板：把推理输入旋转 90°，让模型看到"竖着的人"。
                 * 关键点在模型返回后立即反变换回原图坐标（见 ui_unrotate_kp）。 */
                need_rot = ui_pose_need_rot90();
                if (need_rot != 0u && s_rot_buf != NULL) {
                    ui_rot90_rgb565(s_infer_buf, s_rot_buf, frame_w, frame_h,
                                    APP_CFG_POSE_ROT90_CLOCKWISE);
                    infer_src = s_rot_buf;
                    infer_w = frame_h;      /* 旋转 90° 后宽高交换 */
                    infer_h = frame_w;
                }
            }
        }

        #if APP_CFG_UI_INFER_DIAG
        /* 诊断：每 8 轮打一次「推理侧看到的帧状态 + 每轮周期」，
         * 用于定位「采集已发布但推理拿不到」与「单轮过慢」两类问题。 */
        static uint32_t s_infer_dbg_cnt;
        static TickType_t s_infer_dbg_t0;
        if ((++s_infer_dbg_cnt % 8u) == 0u) {
            const TickType_t now_tick = xTaskGetTickCount();
            const uint32_t loop_ms =
                (uint32_t)(((now_tick - s_infer_dbg_t0) * portTICK_PERIOD_MS) / 8u);
            s_infer_dbg_t0 = now_tick;
            ESP_LOGI(TAG, "[infer] idx=%u %ux%u have=%u paused=%u loop=%ums",
                     (unsigned)src_idx, (unsigned)frame_w, (unsigned)frame_h,
                     (unsigned)have_frame, (unsigned)s_paused, (unsigned)loop_ms);
        }
#endif

        /* 数据源优先级：ESP-DL 真实推理 > mock 合成帧。 */
        s_model_ready = pose_model_is_ready();
        uint8_t use_model = 0u;
        if (have_frame != 0u && s_model_ready != 0u) {
            pose_model_stats_t model_stats;
            if (pose_model_run(infer_src, infer_w, infer_h, &pkt->frame, &model_stats) != 0u) {
                use_model = 1u;
                /* 旋转推理输出的关键点属于"旋转后坐标系"，必须立刻反变换回原图，
                 * 否则骨架、角度、评分全部错位。 */
                if (need_rot != 0u) {
                    ui_unrotate_kp(&pkt->frame, frame_w, frame_h, APP_CFG_POSE_ROT90_CLOCKWISE);
                }
                s_model_ok_cnt++;
                s_last_box_score = pkt->frame.box_score;
                s_last_valid_kp = pkt->frame.valid_kp_count;
                s_last_infer_ms = (uint32_t)(model_stats.total_us / 1000u);
                s_last_pre_ms = (uint32_t)(model_stats.preprocess_us / 1000u);
                s_last_net_ms = (uint32_t)(model_stats.infer_us / 1000u);
                s_last_post_ms = (uint32_t)(model_stats.postprocess_us / 1000u);
                ui_net_stats_add(s_last_net_ms);
            } else {
                /* 帧里没有人：保留画面，但不画假骨架。
                 * 仍然记录本次前向耗时：无人场景下同样能对比 net（A/B 实测需要）。 */
                s_model_none_cnt++;
                s_last_infer_ms = (uint32_t)(model_stats.total_us / 1000u);
                s_last_pre_ms = (uint32_t)(model_stats.preprocess_us / 1000u);
                s_last_net_ms = (uint32_t)(model_stats.infer_us / 1000u);
                s_last_post_ms = (uint32_t)(model_stats.postprocess_us / 1000u);
                ui_net_stats_add(s_last_net_ms);
                s_last_valid_kp = 0u;
                s_last_box_score = 0.0f;
            }
        } else {
            s_last_valid_kp = 0u;
        }

        /* 状态变化时打一条，不刷屏；三种状态分别说明，避免把"本帧没检测到人"
         * 误读成"正在用 mock 假骨架"。 */
        const uint8_t src_state = (use_model != 0u) ? 2u
                                : (s_model_ready != 0u) ? 1u : 0u;
        if (s_source_logged != src_state) {
            s_source_logged = src_state;
            if (src_state == 2u) {
                ESP_LOGI(TAG, "pose source = esp-dl yolo11n-pose (model_ready=1)");
            } else if (src_state == 1u) {
                ESP_LOGI(TAG, "pose source = no person in frame -> skeleton hidden "
                              "(model_ready=1, hold=%u)", (unsigned)s_pose_hold);
            } else {
                ESP_LOGI(TAG, "pose source = mock (model not ready yet)");
            }
        }

        if (use_model == 0u) {
            /* 只有「模型还没就绪」（仍在加载/初始化）才用合成骨架兜底。
             * 模型已就绪但本帧没检测到人时**绝不伪造骨架**：否则屏幕上会一直挂着
             * 一个标准深蹲火柴人，看起来就像"检测到的姿态卡住不动 / 乱飘"。
             *
             * 但也不能一丢检就立刻清空：本机命中率只有 20%~40%，逐帧清空会让骨架
             * "闪一下消失、一两帧后又出现"，观感就是乱飘。这里允许保持
             * APP_CFG_POSE_HOLD_FRAMES 帧（0.5~0.7 s），超过才真正隐藏。 */
            if (s_model_ready == 0u) {
                if (mock_pose_source_next(&s_mock, &pkt->frame) == 0u) {
                    ui_infer_delay(&next, period);
                    continue;
                }
            } else {
                if (s_pose_hold < 0xFFFFu) {
                    s_pose_hold++;
                }
                if (s_pose_hold > APP_CFG_POSE_HOLD_FRAMES) {
                    s_has_frame = 0u;   /* 连续丢检太多：隐藏骨架，只留视频 */
                }
                ui_infer_delay(&next, period);
                continue;
            }
        }
        s_pose_hold = 0u;   /* 本帧检测到人：丢检计数清零 */
        if (pose_eval_process(&s_eval, &pkt->frame, &pkt->filtered, &pkt->eval) == 0u) {
            ui_infer_delay(&next, period);
            continue;
        }
        s_pose_produced++;   /* 真实产出计数（状态栏 pose fps 口径） */

        if (s_scale_warn_logged == 0u && pose_eval_scale_warn(&s_eval) != 0u) {
            s_scale_warn_logged = 1u;
            ESP_LOGW(TAG, "scale calibration unavailable (no user height or bad READY frame): "
                          "using default px/cm, length thresholds need calibration");
        }

        /* 关键两点：投**滤波后帧**（pkt->filtered）而不是原始帧 —— 参数栏的角度是在
         * filtered 上算出来的（pose_eval_process 内部 filter -> features），
         * 骨架必须画同一份点，否则「画面上腿已经蹲下去、数字还停在半路」。
         * 已关闭 5 帧滑动平均（APP_CFG_EVAL_SMOOTH_ENABLED=0），filtered 只比原始帧
         * 多了丢点插值 / 肢长回退 / 跳变限幅，滞后不超过 1 帧。
         * value 只作诊断（渲染用采集任务发布的帧槽）。 */
        app_event_t frame_evt = { .type = EVT_FRAME_READY,
                                  .value = (have_frame != 0u) ? (int32_t)src_idx : (int32_t)UI_NO_FRAME_IDX,
                                  .frame = &pkt->filtered };
        app_event_t eval_evt  = { .type = EVT_POSTURE_WARN, .value = (int32_t)pkt->eval.phase,
                                  .frame = &pkt->eval };
        (void)app_events_send(s_bus, &frame_evt, APP_CFG_UI_EVENT_RECV_TIMEOUT_MS);
        (void)app_events_send(s_bus, &eval_evt, APP_CFG_UI_EVENT_RECV_TIMEOUT_MS);

        if (pose_eval_new_errors(&s_eval) != 0u) {
            app_event_t err_evt = { .type = EVT_ERROR_DETECTED,
                                    .value = (int32_t)pose_eval_new_errors(&s_eval),
                                    .frame = &pkt->eval };
            (void)app_events_send(s_bus, &err_evt, APP_CFG_UI_EVENT_RECV_TIMEOUT_MS);
        }
        if (pose_eval_new_rep(&s_eval) != 0u) {
            app_event_t rep_evt = { .type = EVT_REP_COUNTED, .value = (int32_t)pkt->eval.rep_count,
                                    .frame = &pkt->eval };
            app_event_t set_evt = { .type = EVT_SET_COMPLETE, .value = 0, .frame = &pkt->eval };
            (void)app_events_send(s_bus, &rep_evt, APP_CFG_UI_EVENT_RECV_TIMEOUT_MS);
            (void)app_events_send(s_bus, &set_evt, APP_CFG_UI_EVENT_RECV_TIMEOUT_MS);
        }
        ui_infer_delay(&next, period);
    }
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------ 初始化 / 反初始化 */

void ui_workout_init(void)
{
    memset(&s_state, 0, sizeof(s_state));
    memset(&s_result, 0, sizeof(s_result));
    memset(s_packets, 0, sizeof(s_packets));
    s_height_cm = APP_CFG_UI_HEIGHT_DEFAULT_CM;
    s_mode = WORKOUT_SQUAT;
    s_paused = 1u;
    s_on_running_page = 0u;
    s_height_user_set = 0u;
    s_scale_warn_logged = 0u;
    s_last_log_tick = lv_tick_get();
    s_last_status_tick = s_last_log_tick;

    /* 语音提示任务（core0 / prio 2）。失败只影响播报，不影响训练。 */
    (void)voice_prompt_init();

    app_event_bus_config_t cfg = {
        .queue_length = APP_CFG_UI_WORKOUT_QUEUE_LEN,
        .send_timeout_ms = APP_CFG_EVENT_SEND_TIMEOUT_MS,
        .drop_policy = (uint8_t)APP_CFG_EVENT_DEFAULT_DROP_POLICY,
    };
    if (app_events_create(&cfg, &s_bus) != APP_EVENTS_OK) {
        ESP_LOGE(TAG, "event bus create failed");
        return;
    }

    mock_pose_source_init(&s_mock, s_mode);
    ui_reset_eval();
    /* 三块帧槽 + 一块推理私有副本：采集任务只写 grab 槽、渲染只读 disp 槽、
     * 推理拷到 s_infer_buf。64 字节对齐是 PPA SRM 直接读源帧的硬性要求。 */
    for (uint32_t i = 0u; i < UI_FRAME_SLOTS; ++i) {
        s_pose_frames[i] = (uint8_t *)heap_caps_aligned_calloc(64, 1, APP_CFG_CAMERA_SNAPSHOT_BYTES,
                                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_pose_frames[i] == NULL) {
            ESP_LOGW(TAG, "frame slot %u unavailable", (unsigned)i);
        }
        s_frame_w[i] = 0u;
        s_frame_h[i] = 0u;
    }
    s_infer_buf = (uint8_t *)heap_caps_aligned_calloc(64, 1, APP_CFG_CAMERA_SNAPSHOT_BYTES,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_infer_buf == NULL) {
        ESP_LOGW(TAG, "infer frame buffer unavailable");
    }
    /* 俯卧撑/平板旋转推理输入用的副本。分配失败不影响深蹲，
     * 但俯卧撑/平板会退回"不旋转"的旧行为。 */
    s_rot_buf = (uint8_t *)heap_caps_aligned_calloc(64, 1, APP_CFG_CAMERA_SNAPSHOT_BYTES,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_rot_buf == NULL) {
        ESP_LOGW(TAG, "rotate buffer unavailable, pushup/plank will infer on the raw frame");
    } else {
        ESP_LOGI(TAG, "pose rotate90 for pushup/plank: %s (head must be on the %s)",
                 APP_CFG_POSE_ROT90_ENABLE ? "enabled" : "disabled",
                 APP_CFG_POSE_ROT90_CLOCKWISE ? "left" : "right");
    }
    s_grab_idx = 0u;
    s_display_idx = UI_NO_FRAME_IDX;
    s_pose_seq = 0u;
    s_render_sig_valid = 0u;
    s_prev_frame_count = s_video_frame_count;
    s_log_prev_frames = s_video_frame_count;
    s_disp_fps = 0u;
    s_pose_fps = 0u;
    s_prev_pose_produced = s_pose_produced;
    s_prev_pose_fps = 0u;
    s_render_win = 0u;
    s_video_ppa_cnt = 0u;
    s_video_sw_cnt = 0u;
    s_video_map_ready = 0u;
    s_video_logged = 0u;
    s_has_frame = 0u;
    s_source_logged = 0u;
    s_pose_hold = 0u;
    s_prev_valid = 0u;      /* 插帧历史作废：新一组不能沿用上一组的速度 */
    s_last_rx_ms = 0u;
    s_video_ok = 0u;
    s_video_fail = 0u;
    s_frame_events = 0u;
    s_preview_off = 0u;
    s_model_ready = pose_model_is_ready();
    s_model_ok_cnt = 0u;
    s_model_none_cnt = 0u;
    s_last_box_score = 0.0f;
    s_last_valid_kp = 0u;
    s_last_infer_ms = 0u;
    s_last_pre_ms = 0u;
    s_last_net_ms = 0u;
    s_last_post_ms = 0u;
    const uint32_t period_ms = 1000u / APP_CFG_UI_VIDEO_FPS;
    s_timer = lv_timer_create(ui_timer_cb, period_ms, NULL);

    s_mock_running = 1u;
    /* 开机默认停在「选择页」：推理任务只在训练开始后运行（ui_begin_training
     * 解除暂停），避免选择页/结果页上 10fps 推理空转浪费 CPU 与 PSRAM 带宽。 */
    s_paused = 1u;
    /* 工厂主屏在健身形态下不可达：其画布预览渲染（24fps 逐像素转换 + 抢 LVGL 锁）
     * 没有消费者，全程关闭。训练页视频由 ui_render_video_and_pose 自行渲染。 */
    pose_source_set_preview(0u);
    s_preview_off = 1u;
    /* 采集任务绑 core0（与 LVGL 同核，仅占 2 ms/66 ms）；推理任务绑 core1，
     * 独占一核跑 ~235 ms 前向，不再阻塞采集与渲染。 */
    const BaseType_t grab_ok = xTaskCreatePinnedToCore(ui_video_grab_task, "video_grab",
                                                       APP_CFG_UI_MOCK_TASK_STACK, NULL,
                                                       APP_CFG_UI_VIDEO_GRAB_PRIO, &s_grab_task,
                                                       APP_CFG_UI_VIDEO_GRAB_CORE);
    const BaseType_t infer_ok = xTaskCreatePinnedToCore(ui_pose_source_task, "pose_src",
                                                        APP_CFG_UI_MOCK_TASK_STACK, NULL,
                                                        APP_CFG_UI_MOCK_TASK_PRIO, &s_mock_task,
                                                        APP_CFG_INFER_TASK_CORE);
    if (grab_ok != pdPASS || infer_ok != pdPASS) {
        ESP_LOGE(TAG, "task create failed: video_grab=%d pose_src=%d",
                 (int)grab_ok, (int)infer_ok);
    }
    ESP_LOGI(TAG, "ui workout ready (timer %u ms @ %u fps, model_ready=%u slots=%u queue=%u)",
             (unsigned)period_ms, (unsigned)APP_CFG_UI_VIDEO_FPS,
             (unsigned)s_model_ready, (unsigned)UI_FRAME_SLOTS,
             (unsigned)APP_CFG_UI_WORKOUT_QUEUE_LEN);

#if APP_CFG_UI_AUTOSTART_TRAINING
    /* 仅实测用：延迟到 LVGL 定时器（LVGL 上下文）里再切页并开始训练。
     * 不能在 init 里直接调 ui_workout_show_running()：那是 main 任务上下文，
     * 非线程安全地调用 lv_screen_load() 会让 LVGL 线程卡住（表现为 draw=0、
     * 采集不发布帧）。见 ui_timer_cb 开头的 s_autostart_pending 处理。 */
    s_autostart_pending = 1u;
#endif
}

void ui_workout_deinit(void)
{
    s_mock_running = 0u;
    for (uint32_t i = 0u; i < UI_FRAME_SLOTS; ++i) {
        if (s_pose_frames[i] != NULL) {
            heap_caps_free(s_pose_frames[i]);
            s_pose_frames[i] = NULL;
        }
    }
    if (s_infer_buf != NULL) {
        heap_caps_free(s_infer_buf);
        s_infer_buf = NULL;
    }
    if (s_rot_buf != NULL) {
        heap_caps_free(s_rot_buf);
        s_rot_buf = NULL;
    }
    if (s_ppa_srm != NULL) {
        (void)ppa_unregister_client(s_ppa_srm);
        s_ppa_srm = NULL;
    }
    s_ppa_state = 0u;
    s_display_idx = UI_NO_FRAME_IDX;
    /* 工厂主屏预览在健身形态下无消费者，反初始化时同样保持关闭。 */
    s_preview_off = 0u;
    s_draw_buf = NULL;
    s_draw_stride = 0u;
    s_video_map_ready = 0u;
    s_has_frame = 0u;
    if (s_timer != NULL) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_bus != NULL) {
        ESP_LOGI(TAG, "event bus overflow total=%u", (unsigned)app_events_overflow_count(s_bus));
        app_events_destroy(s_bus);
        s_bus = NULL;
    }
    s_mock_task = NULL;
    s_grab_task = NULL;
}
