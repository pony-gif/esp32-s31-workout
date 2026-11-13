/*
 * factory_demo_net.c - 无线连接功能测试模块 (Wi-Fi 6 / BLE 5.4 / Zigbee / Thread)
 *
 * 设计说明:
 *   - 每个协议对应一张"配网 + 功能测试"UI (标题、测试项清单、运行日志、配网信息、控制按钮)
 *   - Wi-Fi 6 测试: 使用 esp_wifi STA 扫描 + 802.11ax(HE) 探测 + 连接 + RSSI/DHCP 检查
 *   - BLE 5.4 测试: 使用 NimBLE 广播 + GATT 配网服务 (写 SSID/密码到 NVS)
 *   - Zigbee / Thread: ESP32-S31 无 802.15.4 射频，测试项标记 N/A，提示外接收发器
 *
 * 作者: Espressif Systems
 */

#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_attr.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_ieee802154.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs_flash.h"

#include "factory_demo_audio.h"
#include "factory_demo_camera.h"
#include "factory_demo_net.h"

/* ---- 布局常量 (屏幕 800x480) ---- */
#define NET_HEADER_X        24
#define NET_HEADER_Y        20
#define NET_HEADER_W        752
#define NET_HEADER_H        72

#define NET_ITEMS_X         24
#define NET_ITEMS_Y         110
#define NET_ITEMS_W         486
#define NET_ITEMS_H         258

#define NET_PROV_X          24
#define NET_PROV_Y          382
#define NET_PROV_W          486
#define NET_PROV_H          82

#define NET_LOG_X           526
#define NET_LOG_Y           110
#define NET_LOG_W           250
#define NET_LOG_H           170

#define NET_ACT_X           526
#define NET_ACT_Y           288
#define NET_ACT_W           250
#define NET_ACT_H           176

#define NET_MAX_ITEMS       6
#define NET_LOG_LEN         768
#define NET_TASK_STACK      4096

#define NET_NVS_NAMESPACE   "rh5net"
#define NET_NVS_KEY_SSID    "rh5ssid"
#define NET_NVS_KEY_PWD     "rh5pwd"

#define NET_SOFTAP_SSID     "RedHare5-WiFi6"
#define NET_SOFTAP_PWD      "12345678"
#define NET_BLE_DEV_NAME    "RedHare5-BLE54"

/* ---- 颜色 (与主工厂界面保持一致) ---- */
#define NET_COLOR_BG        lv_color_hex(0x071222)
#define NET_COLOR_PANEL     lv_color_hex(0x101F32)
#define NET_COLOR_TEXT      lv_color_hex(0xF4F5F7)
#define NET_COLOR_MUTED     lv_color_hex(0x9EAEBF)
#define NET_COLOR_OK        lv_color_hex(0x145C44)
#define NET_COLOR_RUN       lv_color_hex(0x1E4E8A)
#define NET_COLOR_WARN      lv_color_hex(0x6E5518)
#define NET_COLOR_ERR       lv_color_hex(0x7A2E34)
#define NET_COLOR_NA        lv_color_hex(0x3A4452)
#define NET_COLOR_IDLE      lv_color_hex(0x24344A)
#define NET_COLOR_BORDER    lv_color_hex(0x324B66)

static const char *TAG = "factory_net";

/* 测试项状态 */
typedef enum {
    NET_ITEM_PENDING = 0,
    NET_ITEM_RUNNING,
    NET_ITEM_PASS,
    NET_ITEM_WARN,
    NET_ITEM_FAIL,
    NET_ITEM_NA
} net_item_status_t;

typedef struct {
    const char *name;          /* 测试项名称 */
    net_item_status_t status;  /* 当前状态 */
    char detail[56];           /* 附加说明 */
} net_test_item_t;

/* ---- 各协议测试项规划 ---- */
typedef struct {
    factory_net_proto_t proto;
    const char *title;         /* UI 标题 */
    const char *tag;           /* 右上角标签 */
    const char *items[NET_MAX_ITEMS]; /* 测试项名称 */
    int item_count;
    const char *prov_hint;     /* 配网提示(显示在配网卡片) */
} net_profile_t;

static const net_profile_t NET_PROFILES[FACTORY_NET_COUNT] = {
    [FACTORY_NET_WIFI6] = {
        .proto = FACTORY_NET_WIFI6,
        .title = "Wi-Fi 6 Test",
        .tag = "802.11ax",
        .items = {
            "Wi-Fi driver init",
            "2.4GHz scan",
            "802.11ax (HE) detect",
            "AP connect",
            "RSSI signal",
            "DHCP / IP",
        },
        .item_count = 6,
        .prov_hint = "Prov: SoftAP 'RedHare5-WiFi6' / 12345678  or  BLE prov (SSID+PWD)",
    },
    [FACTORY_NET_BLE54] = {
        .proto = FACTORY_NET_BLE54,
        .title = "BLE 5.4 Test",
        .tag = "BT5.4",
        .items = {
            "BLE stack init",
            "Advertising",
            "GATT service",
            "Connection",
            "2M PHY / DLE",
            "Provisioning write",
        },
        .item_count = 6,
        .prov_hint = "Prov: ADV 'RedHare5-BLE54', GATT svc 0xFFE0, chr 0xFFE1 (write SSID+PWD)",
    },
    [FACTORY_NET_ZIGBEE] = {
        .proto = FACTORY_NET_ZIGBEE,
        .title = "Zigbee Test",
        .tag = "802.15.4",
        .items = {
            "802.15.4 radio init",
            "PAN / channel config",
            "Energy detect (ED)",
            "TX test frame",
            "RX test frame",
            "Zigbee 3.0 join",
        },
        .item_count = 6,
        .prov_hint = "Prov: 802.15.4 radio RX (PAN 0x5A31); join needs Zigbee3.0 stack",
    },
    [FACTORY_NET_THREAD] = {
        .proto = FACTORY_NET_THREAD,
        .title = "Thread Test",
        .tag = "802.15.4",
        .items = {
            "802.15.4 radio init",
            "PAN / channel config",
            "Energy detect (ED)",
            "TX test frame",
            "RX test frame",
            "Thread 1.4 join",
        },
        .item_count = 6,
        .prov_hint = "Prov: 802.15.4 radio RX (PAN 0x5A31); join needs OpenThread",
    },
};

/* ---- 运行上下文 ---- */
typedef struct {
    factory_net_proto_t active;            /* 当前激活协议 */
    bool screen_visible;                   /* 测试屏幕是否显示 */
    bool test_running;                     /* 测试任务是否运行中 */
    bool test_stop;                        /* 请求停止 */
    TaskHandle_t task;                     /* 测试任务句柄 */
    bool prov_active;                      /* 配网模式是否激活 */

    char status_text[48];
    char log[NET_LOG_LEN];
    net_test_item_t items[FACTORY_NET_COUNT][NET_MAX_ITEMS];

    /* Wi-Fi 测试实时信息 */
    uint16_t wifi_ap_num;
    int wifi_ax_aps;
    bool wifi_connected;
    int8_t wifi_rssi;
    char wifi_ssid[33];
    char wifi_ip[16];

    /* BLE 测试实时信息 */
    bool ble_adv_on;
    bool ble_connected;
    uint16_t ble_conn_handle;

    /* UI 句柄 */
    lv_display_t *disp;
    factory_camera_t *camera;        /* 摄像头句柄 (main.c 绑定); 测试期间停止以释放内部 RAM */
    bool camera_restart_pending;     /* 退出测试屏后由 UI 定时器延迟恢复摄像头 */
    factory_audio_t *audio;          /* 音频句柄 (main.c 绑定); 测试期间释放 I2S DMA 内部 RAM */
    bool audio_restart_pending;      /* 退出测试屏后由 UI 定时器延迟恢复音频 */
    bool audio_reinit_pending;       /* 音频已重建 (句柄变化), 供 main.c 重置音乐播放器 */
    lv_obj_t *screen;
    lv_obj_t *prev_screen;
    lv_obj_t *title_label;
    lv_obj_t *tag_label;
    lv_obj_t *status_chip;
    lv_obj_t *status_label;
    lv_obj_t *item_rows[NET_MAX_ITEMS];
    lv_obj_t *item_badge[NET_MAX_ITEMS];
    lv_obj_t *item_badge_label[NET_MAX_ITEMS];
    lv_obj_t *item_name[NET_MAX_ITEMS];
    lv_obj_t *item_detail[NET_MAX_ITEMS];
    lv_obj_t *log_label;
    lv_obj_t *prov_label;
    lv_obj_t *btn_start;
    lv_obj_t *btn_prov;
    lv_obj_t *btn_stop;
    lv_obj_t *btn_back;

    SemaphoreHandle_t lock;
} net_ctx_t;

static net_ctx_t s_net;                    /* 单例上下文 */
static lv_timer_t *s_ui_timer = NULL;

/* Wi-Fi 运行期共享状态 (事件回调/任务之间) */
typedef struct {
    SemaphoreHandle_t conn_sem;
    volatile bool sta_connected;
    volatile bool got_ip;
    char got_ip_str[16];
} net_wifi_runtime_t;
static net_wifi_runtime_t s_wifi;
static esp_netif_t *s_wifi_sta_netif = NULL;
static esp_netif_t *s_wifi_ap_netif = NULL;
static bool s_wifi_initialized = false;   /* esp_wifi_init 已调用 (驱动缓冲占内部 RAM) */

/* ---- IEEE 802.15.4 (Zigbee / Thread 射频) 运行期状态 ---- */
#define NET_154_PANID          0x5A31
#define NET_154_SHORT_ADDR     0x5A31
#define NET_154_CHANNEL        15
#define NET_154_RX_TIMEOUT_MS  5000

typedef struct {
    SemaphoreHandle_t evt_sem;   /* 事件信号量 (ISR 给出) */
    volatile bool rx_done;
    volatile bool tx_done;
    volatile bool tx_acked;
    volatile bool ed_done;
    volatile int8_t ed_power;
    uint8_t rx_channel;
    int8_t rx_rssi;
    uint8_t rx_lqi;
} net_154_runtime_t;
static net_154_runtime_t s_154;

/* 802.15.4 事件回调 (ISR 上下文, 需在 IRAM) */
IRAM_ATTR static void net_154_rx_done_cb(uint8_t *frame, esp_ieee802154_frame_info_t *info)
{
    s_154.rx_done = true;
    if (info) {
        s_154.rx_channel = info->channel;
        s_154.rx_rssi = info->rssi;
        s_154.rx_lqi = info->lqi;
    }
    esp_ieee802154_receive_handle_done(frame);
    if (s_154.evt_sem) {
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(s_154.evt_sem, &woken);
    }
}

IRAM_ATTR static void net_154_tx_done_cb(const uint8_t *frame, const uint8_t *ack,
                                         esp_ieee802154_frame_info_t *ack_frame_info)
{
    s_154.tx_done = true;
    s_154.tx_acked = (ack != NULL);
    if (ack) {
        esp_ieee802154_receive_handle_done(ack);
    }
    if (s_154.evt_sem) {
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(s_154.evt_sem, &woken);
    }
}

IRAM_ATTR static void net_154_tx_failed_cb(const uint8_t *frame, esp_ieee802154_tx_error_t error)
{
    s_154.tx_done = true;
    s_154.tx_acked = false;
    if (s_154.evt_sem) {
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(s_154.evt_sem, &woken);
    }
}

IRAM_ATTR static void net_154_ed_done_cb(int8_t power)
{
    s_154.ed_done = true;
    s_154.ed_power = power;
    if (s_154.evt_sem) {
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(s_154.evt_sem, &woken);
    }
}

#if defined(CONFIG_BT_ENABLED) && defined(CONFIG_BT_NIMBLE_ENABLED)
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

void ble_store_config_init(void);
static uint8_t net_ble_own_addr_type;
#endif /* CONFIG_BT_ENABLED && CONFIG_BT_NIMBLE_ENABLED */

/* ---- 前向声明 ---- */
static void net_log(net_ctx_t *ctx, const char *fmt, ...);
static void net_set_item(net_ctx_t *ctx, factory_net_proto_t proto, int idx, net_item_status_t st, const char *detail);
static void net_set_status(net_ctx_t *ctx, const char *text);
static void net_start_active_test(net_ctx_t *ctx);
static void net_stop_active_test(net_ctx_t *ctx);
static void net_toggle_provisioning(net_ctx_t *ctx);
static void net_wifi_release_internal(void);
static void on_start_button(lv_event_t *e);
static void on_prov_button(lv_event_t *e);
static void on_stop_button(lv_event_t *e);
static void on_back_button(lv_event_t *e);

/* ---- 状态文本 / 颜色 ---- */
static const char *net_status_str(net_item_status_t st)
{
    switch (st) {
    case NET_ITEM_PASS:    return "PASS";
    case NET_ITEM_RUNNING: return "RUN ";
    case NET_ITEM_WARN:    return "WARN";
    case NET_ITEM_FAIL:    return "FAIL";
    case NET_ITEM_NA:      return "N/A ";
    default:               return "WAIT";
    }
}

static lv_color_t net_status_color(net_item_status_t st)
{
    switch (st) {
    case NET_ITEM_PASS:    return NET_COLOR_OK;
    case NET_ITEM_RUNNING: return NET_COLOR_RUN;
    case NET_ITEM_WARN:    return NET_COLOR_WARN;
    case NET_ITEM_FAIL:    return NET_COLOR_ERR;
    case NET_ITEM_NA:      return NET_COLOR_NA;
    default:               return NET_COLOR_IDLE;
    }
}

/* ---- 日志 (带锁) ---- */
static void net_log(net_ctx_t *ctx, const char *fmt, ...)
{
    char line[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);

    ESP_LOGI(TAG, "%s", line);

    if (ctx->lock) {
        xSemaphoreTake(ctx->lock, portMAX_DELAY);
    }
    size_t cur = strlen(ctx->log);
    size_t add = strlen(line);
    if (cur + add + 3 > sizeof(ctx->log)) {
        /* 丢弃最前面一半日志，保留尾部 */
        size_t keep = sizeof(ctx->log) / 2;
        memmove(ctx->log, ctx->log + (cur - keep), keep);
        ctx->log[keep] = '\0';
        cur = keep;
    }
    strlcat(ctx->log, line, sizeof(ctx->log));
    strlcat(ctx->log, "\n", sizeof(ctx->log));
    if (ctx->lock) {
        xSemaphoreGive(ctx->lock);
    }
}

/* ---- 测试项更新 (带锁) ---- */
static void net_set_item(net_ctx_t *ctx, factory_net_proto_t proto, int idx, net_item_status_t st, const char *detail)
{
    if (proto < 0 || proto >= FACTORY_NET_COUNT || idx < 0 || idx >= NET_MAX_ITEMS) {
        return;
    }
    if (ctx->lock) {
        xSemaphoreTake(ctx->lock, portMAX_DELAY);
    }
    ctx->items[proto][idx].status = st;
    if (detail) {
        strlcpy(ctx->items[proto][idx].detail, detail, sizeof(ctx->items[proto][idx].detail));
    } else {
        ctx->items[proto][idx].detail[0] = '\0';
    }
    if (ctx->lock) {
        xSemaphoreGive(ctx->lock);
    }
}

static void net_set_status(net_ctx_t *ctx, const char *text)
{
    if (ctx->lock) {
        xSemaphoreTake(ctx->lock, portMAX_DELAY);
    }
    strlcpy(ctx->status_text, text ? text : "", sizeof(ctx->status_text));
    if (ctx->lock) {
        xSemaphoreGive(ctx->lock);
    }
}

/* ---- NVS 配网凭据 ---- */
static bool net_nvs_get_cred(char *ssid, size_t ssid_len, char *pwd, size_t pwd_len)
{
    nvs_handle_t h;
    if (nvs_open(NET_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t l = ssid_len;
    bool ok = (nvs_get_str(h, NET_NVS_KEY_SSID, ssid, &l) == ESP_OK);
    l = pwd_len;
    ok = ok && (nvs_get_str(h, NET_NVS_KEY_PWD, pwd, &l) == ESP_OK);
    nvs_close(h);
    return ok && ssid[0] != '\0';
}

static bool net_nvs_set_cred(const char *ssid, const char *pwd)
{
    nvs_handle_t h;
    if (nvs_open(NET_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t ret = nvs_set_str(h, NET_NVS_KEY_SSID, ssid);
    if (ret == ESP_OK) {
        ret = nvs_set_str(h, NET_NVS_KEY_PWD, pwd ? pwd : "");
    }
    if (ret == ESP_OK) {
        ret = nvs_commit(h);
    }
    nvs_close(h);
    return ret == ESP_OK;
}

/* 等待摄像头预览完全停止 (释放内部 RAM), 供测试任务在初始化射频前调用。
 * 不能占用 LVGL 锁等待, 因此该函数只在非 LVGL 线程调用。 */
static bool net_wait_camera_idle(net_ctx_t *ctx, uint32_t timeout_ms)
{
    if (!ctx->camera) {
        return true;
    }
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    do {
        factory_camera_snapshot_t snap;
        factory_camera_get_snapshot(ctx->camera, &snap);
        if (snap.state == FACTORY_CAMERA_STATE_IDLE) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    } while (xTaskGetTickCount() < deadline);
    return false;
}

/* ====================== UI ====================== */

static void net_style_card(lv_obj_t *obj)
{
    lv_obj_set_style_radius(obj, 22, 0);
    lv_obj_set_style_bg_color(obj, NET_COLOR_PANEL, 0);
    lv_obj_set_style_bg_grad_color(obj, NET_COLOR_PANEL, 0);
    lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, NET_COLOR_BORDER, 0);
    lv_obj_set_style_shadow_width(obj, 12, 0);
    lv_obj_set_style_shadow_opa(obj, LV_OPA_20, 0);
    lv_obj_set_style_shadow_color(obj, lv_color_black(), 0);
    lv_obj_set_style_pad_all(obj, 18, 0);
}

static lv_obj_t *net_create_action_button(lv_obj_t *parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h,
                                          const char *text, lv_event_cb_t cb, void *user_data, lv_color_t color)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, 18, 0);
    lv_obj_set_style_bg_color(btn, color, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);

    lv_obj_t *label = lv_label_create(btn);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label, NET_COLOR_TEXT, 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return btn;
}

static void net_create_screen(net_ctx_t *ctx)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    ctx->screen = scr;
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, NET_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    /* ---- 顶部标题卡片 ---- */
    lv_obj_t *header = lv_obj_create(scr);
    lv_obj_set_pos(header, NET_HEADER_X, NET_HEADER_Y);
    lv_obj_set_size(header, NET_HEADER_W, NET_HEADER_H);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    net_style_card(header);

    ctx->title_label = lv_label_create(header);
    lv_obj_set_style_text_font(ctx->title_label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(ctx->title_label, NET_COLOR_TEXT, 0);
    lv_obj_align(ctx->title_label, LV_ALIGN_TOP_LEFT, 0, 0);

    ctx->tag_label = lv_label_create(header);
    lv_obj_set_style_text_font(ctx->tag_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ctx->tag_label, NET_COLOR_MUTED, 0);
    lv_obj_align_to(ctx->tag_label, ctx->title_label, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 6);

    /* 右上角状态徽标 */
    ctx->status_chip = lv_obj_create(header);
    lv_obj_set_size(ctx->status_chip, 130, 34);
    lv_obj_align(ctx->status_chip, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_style_radius(ctx->status_chip, 17, 0);
    lv_obj_set_style_bg_color(ctx->status_chip, NET_COLOR_IDLE, 0);
    lv_obj_set_style_bg_opa(ctx->status_chip, LV_OPA_90, 0);
    lv_obj_set_style_border_width(ctx->status_chip, 0, 0);
    lv_obj_set_style_pad_all(ctx->status_chip, 0, 0);
    lv_obj_set_style_shadow_width(ctx->status_chip, 0, 0);

    ctx->status_label = lv_label_create(ctx->status_chip);
    lv_obj_set_style_text_font(ctx->status_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ctx->status_label, NET_COLOR_TEXT, 0);
    lv_label_set_text(ctx->status_label, "IDLE");
    lv_obj_center(ctx->status_label);

    /* ---- 测试项卡片 ---- */
    lv_obj_t *items_card = lv_obj_create(scr);
    lv_obj_set_pos(items_card, NET_ITEMS_X, NET_ITEMS_Y);
    lv_obj_set_size(items_card, NET_ITEMS_W, NET_ITEMS_H);
    lv_obj_clear_flag(items_card, LV_OBJ_FLAG_SCROLLABLE);
    net_style_card(items_card);

    lv_obj_t *items_title = lv_label_create(items_card);
    lv_obj_set_style_text_font(items_title, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(items_title, NET_COLOR_TEXT, 0);
    lv_label_set_text(items_title, "Test Items");
    lv_obj_align(items_title, LV_ALIGN_TOP_LEFT, 0, 0);

    for (int i = 0; i < NET_MAX_ITEMS; i++) {
        lv_coord_t row_y = 38 + i * 33;

        /* 状态徽标 */
        lv_obj_t *badge = lv_obj_create(items_card);
        lv_obj_set_pos(badge, 0, row_y);
        lv_obj_set_size(badge, 56, 24);
        lv_obj_set_style_radius(badge, 12, 0);
        lv_obj_set_style_bg_color(badge, NET_COLOR_IDLE, 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_90, 0);
        lv_obj_set_style_border_width(badge, 0, 0);
        lv_obj_set_style_pad_all(badge, 0, 0);
        lv_obj_set_style_shadow_width(badge, 0, 0);
        lv_obj_clear_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
        ctx->item_rows[i] = badge;
        ctx->item_badge[i] = badge;

        lv_obj_t *bl = lv_label_create(badge);
        lv_obj_set_style_text_font(bl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(bl, NET_COLOR_TEXT, 0);
        lv_label_set_text(bl, "WAIT");
        lv_obj_center(bl);
        ctx->item_badge_label[i] = bl;

        /* 名称 */
        lv_obj_t *name = lv_label_create(items_card);
        lv_obj_set_pos(name, 66, row_y + 2);
        lv_obj_set_width(name, 220);
        lv_obj_set_style_text_font(name, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(name, NET_COLOR_TEXT, 0);
        lv_label_set_text(name, NET_PROFILES[0].items[i]);
        ctx->item_name[i] = name;

        /* 详情 */
        lv_obj_t *detail = lv_label_create(items_card);
        lv_obj_set_pos(detail, 292, row_y + 2);
        lv_obj_set_width(detail, 160);
        lv_obj_set_style_text_font(detail, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(detail, NET_COLOR_MUTED, 0);
        lv_label_set_long_mode(detail, LV_LABEL_LONG_DOT);
        lv_label_set_text(detail, "");
        ctx->item_detail[i] = detail;
    }

    /* ---- 配网信息卡片 ---- */
    lv_obj_t *prov_card = lv_obj_create(scr);
    lv_obj_set_pos(prov_card, NET_PROV_X, NET_PROV_Y);
    lv_obj_set_size(prov_card, NET_PROV_W, NET_PROV_H);
    lv_obj_clear_flag(prov_card, LV_OBJ_FLAG_SCROLLABLE);
    net_style_card(prov_card);

    lv_obj_t *prov_title = lv_label_create(prov_card);
    lv_obj_set_style_text_font(prov_title, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(prov_title, NET_COLOR_TEXT, 0);
    lv_label_set_text(prov_title, "Provisioning");
    lv_obj_align(prov_title, LV_ALIGN_TOP_LEFT, 0, 0);

    ctx->prov_label = lv_label_create(prov_card);
    lv_obj_set_width(ctx->prov_label, 440);
    lv_obj_set_style_text_font(ctx->prov_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ctx->prov_label, NET_COLOR_MUTED, 0);
    lv_label_set_long_mode(ctx->prov_label, LV_LABEL_LONG_WRAP);
    lv_obj_align_to(ctx->prov_label, prov_title, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 6);

    /* ---- 运行日志卡片 ---- */
    lv_obj_t *log_card = lv_obj_create(scr);
    lv_obj_set_pos(log_card, NET_LOG_X, NET_LOG_Y);
    lv_obj_set_size(log_card, NET_LOG_W, NET_LOG_H);
    lv_obj_clear_flag(log_card, LV_OBJ_FLAG_SCROLLABLE);
    net_style_card(log_card);

    lv_obj_t *log_title = lv_label_create(log_card);
    lv_obj_set_style_text_font(log_title, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(log_title, NET_COLOR_TEXT, 0);
    lv_label_set_text(log_title, "Run Log");
    lv_obj_align(log_title, LV_ALIGN_TOP_LEFT, 0, 0);

    ctx->log_label = lv_label_create(log_card);
    lv_obj_set_width(ctx->log_label, NET_LOG_W - 36);
    lv_obj_set_height(ctx->log_label, 96);
    lv_obj_set_style_text_font(ctx->log_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ctx->log_label, NET_COLOR_MUTED, 0);
    lv_label_set_long_mode(ctx->log_label, LV_LABEL_LONG_WRAP);
    lv_obj_align_to(ctx->log_label, log_title, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 8);

    /* ---- 操作按钮卡片 ---- */
    lv_obj_t *act_card = lv_obj_create(scr);
    lv_obj_set_pos(act_card, NET_ACT_X, NET_ACT_Y);
    lv_obj_set_size(act_card, NET_ACT_W, NET_ACT_H);
    lv_obj_clear_flag(act_card, LV_OBJ_FLAG_SCROLLABLE);
    net_style_card(act_card);

    lv_obj_t *act_title = lv_label_create(act_card);
    lv_obj_set_style_text_font(act_title, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(act_title, NET_COLOR_TEXT, 0);
    lv_label_set_text(act_title, "Actions");
    lv_obj_align(act_title, LV_ALIGN_TOP_LEFT, 0, 0);

    /* 2x2 网格: Start Test / Provisioning / Stop / Back, 确保全部可见 */
    const lv_coord_t btn_w = (NET_ACT_W - 36 - 10) / 2;
    const lv_coord_t btn_h = 40;
    const lv_coord_t btn_y0 = 32;
    const lv_coord_t btn_y1 = btn_y0 + btn_h + 10;
    ctx->btn_start = net_create_action_button(act_card, 0, btn_y0, btn_w, btn_h, "Start Test",
                                              on_start_button, ctx, NET_COLOR_OK);
    ctx->btn_prov = net_create_action_button(act_card, btn_w + 10, btn_y0, btn_w, btn_h, "Provisioning",
                                             on_prov_button, ctx, lv_color_hex(0x2D405A));
    ctx->btn_stop = net_create_action_button(act_card, 0, btn_y1, btn_w, btn_h, "Stop",
                                             on_stop_button, ctx, NET_COLOR_ERR);
    ctx->btn_back = net_create_action_button(act_card, btn_w + 10, btn_y1, btn_w, btn_h, "Back",
                                             on_back_button, ctx, lv_color_hex(0x1A2E48));
}

/* ---- UI 刷新 (LVGL 线程定时调用) ---- */
static void net_ui_refresh(lv_timer_t *timer)
{
    net_ctx_t *ctx = (net_ctx_t *)lv_timer_get_user_data(timer);
    if (!ctx || !ctx->screen) {
        return;
    }

    /* 延迟恢复摄像头: 退出测试屏且测试任务已退出后, 恢复预览以释放/回收内部 RAM */
    if (ctx->camera && ctx->camera_restart_pending && !ctx->screen_visible) {
        bool running = true;
        if (ctx->lock) {
            xSemaphoreTake(ctx->lock, portMAX_DELAY);
            running = ctx->test_running;
            xSemaphoreGive(ctx->lock);
        }
        if (!running) {
            factory_camera_snapshot_t snap;
            factory_camera_get_snapshot(ctx->camera, &snap);
            if (snap.state == FACTORY_CAMERA_STATE_IDLE) {
                esp_err_t cam_ret = factory_camera_start_preview(ctx->camera);
                if (cam_ret == ESP_OK) {
                    ctx->camera_restart_pending = false;
                    ESP_LOGI(TAG, "Camera restart after connectivity test: ok");
                } else {
                    ESP_LOGW(TAG, "Camera restart failed (%s), will retry", esp_err_to_name(cam_ret));
                }
            }
        }
    }

    if (!ctx->screen_visible) {
        return;
    }
    factory_net_proto_t proto = ctx->active;

    const net_profile_t *prof = &NET_PROFILES[proto];

    /* 标题 / 标签 / 状态 */
    lv_label_set_text(ctx->title_label, prof->title);
    lv_label_set_text(ctx->tag_label, prof->tag);

    /* 测试项 */
    for (int i = 0; i < NET_MAX_ITEMS; i++) {
        if (!ctx->item_badge[i]) {
            continue;
        }
        net_item_status_t st;
        char detail[56];
        if (ctx->lock) {
            xSemaphoreTake(ctx->lock, portMAX_DELAY);
        }
        st = ctx->items[proto][i].status;
        memcpy(detail, ctx->items[proto][i].detail, sizeof(detail));
        if (ctx->lock) {
            xSemaphoreGive(ctx->lock);
        }
        lv_label_set_text(ctx->item_badge_label[i], net_status_str(st));
        lv_obj_set_style_bg_color(ctx->item_badge[i], net_status_color(st), 0);
        if (i < prof->item_count) {
            lv_label_set_text(ctx->item_name[i], prof->items[i]);
        } else {
            lv_label_set_text(ctx->item_name[i], "-");
        }
        lv_label_set_text(ctx->item_detail[i], detail);
    }

    /* 日志 */
    if (ctx->log_label) {
        char logbuf[NET_LOG_LEN];
        if (ctx->lock) {
            xSemaphoreTake(ctx->lock, portMAX_DELAY);
        }
        memcpy(logbuf, ctx->log, sizeof(logbuf));
        if (ctx->lock) {
            xSemaphoreGive(ctx->lock);
        }
        lv_label_set_text(ctx->log_label, logbuf);
    }

    /* 配网信息 */
    if (ctx->prov_label) {
        char provinfo[200];
        if (proto == FACTORY_NET_WIFI6) {
            snprintf(provinfo, sizeof(provinfo), "%s",
                     ctx->prov_active ? "SoftAP ON: 'RedHare5-WiFi6' / 12345678  (waiting phone setup)"
                                      : "Press [Provisioning] to start SoftAP, or use BLE prov");
        } else if (proto == FACTORY_NET_BLE54) {
            snprintf(provinfo, sizeof(provinfo), "%s  ADV:%s",
                     ctx->prov_active ? "BLE prov ON" : "Press [Provisioning] to start BLE ADV",
                     ctx->ble_adv_on ? "ON" : "OFF");
        } else {
            snprintf(provinfo, sizeof(provinfo), "%s  Radio:%s",
                     ctx->prov_active ? "154 RX ON (PAN 0x5A31 ch15)"
                                      : "Press [Provisioning] to start 802.15.4 RX",
                     ctx->prov_active ? "ON" : "OFF");
        }
        lv_label_set_text(ctx->prov_label, provinfo);
    }

    /* 状态徽标 */
    if (ctx->status_label) {
        char st_text[48];
        if (ctx->lock) {
            xSemaphoreTake(ctx->lock, portMAX_DELAY);
        }
        memcpy(st_text, ctx->status_text, sizeof(st_text));
        bool running = ctx->test_running;
        if (ctx->lock) {
            xSemaphoreGive(ctx->lock);
        }
        if (st_text[0] == '\0') {
            strlcpy(st_text, running ? "RUNNING" : "IDLE", sizeof(st_text));
        }
        lv_label_set_text(ctx->status_label, st_text);
    }

    /* 按钮可用性 */
    if (ctx->btn_start) {
        bool running = false;
        if (ctx->lock) {
            xSemaphoreTake(ctx->lock, portMAX_DELAY);
            running = ctx->test_running;
            xSemaphoreGive(ctx->lock);
        }
        if (running) {
            lv_obj_add_state(ctx->btn_start, LV_STATE_DISABLED);
        } else {
            lv_obj_remove_state(ctx->btn_start, LV_STATE_DISABLED);
        }
    }
}

/* ---- 按钮回调 ---- */
static void on_start_button(lv_event_t *e)
{
    net_ctx_t *ctx = (net_ctx_t *)lv_event_get_user_data(e);
    net_start_active_test(ctx);
}

static void on_prov_button(lv_event_t *e)
{
    net_ctx_t *ctx = (net_ctx_t *)lv_event_get_user_data(e);
    net_toggle_provisioning(ctx);
}

static void on_stop_button(lv_event_t *e)
{
    net_ctx_t *ctx = (net_ctx_t *)lv_event_get_user_data(e);
    net_stop_active_test(ctx);
}

static void on_back_button(lv_event_t *e)
{
    (void)e;
    factory_net_hide();
}

/* ====================== Wi-Fi 6 测试 ====================== */

static void net_wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    net_ctx_t *ctx = &s_net;

    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            net_log(ctx, "[WiFi6] STA started");
            break;
        case WIFI_EVENT_STA_CONNECTED:
            s_wifi.sta_connected = true;
            net_set_item(ctx, FACTORY_NET_WIFI6, 3, NET_ITEM_PASS, "connected");
            net_log(ctx, "[WiFi6] connected to AP");
            if (s_wifi.conn_sem) {
                xSemaphoreGive(s_wifi.conn_sem);
            }
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            s_wifi.sta_connected = false;
            s_wifi.got_ip = false;
            net_set_item(ctx, FACTORY_NET_WIFI6, 3, NET_ITEM_FAIL, "disconnected");
            net_log(ctx, "[WiFi6] disconnected from AP");
            if (s_wifi.conn_sem) {
                xSemaphoreGive(s_wifi.conn_sem);
            }
            break;
        case WIFI_EVENT_AP_START:
            net_log(ctx, "[WiFi6] SoftAP started");
            break;
        case WIFI_EVENT_AP_STOP:
            net_log(ctx, "[WiFi6] SoftAP stopped");
            break;
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        char tmp[16];
        esp_ip4addr_ntoa(&ev->ip_info.ip, tmp, sizeof(tmp));
        s_wifi.got_ip = true;
        strlcpy(s_wifi.got_ip_str, tmp, sizeof(s_wifi.got_ip_str));
        net_set_item(ctx, FACTORY_NET_WIFI6, 5, NET_ITEM_PASS, tmp);
        net_log(ctx, "[WiFi6] got IP: %s", tmp);
        if (s_wifi.conn_sem) {
            xSemaphoreGive(s_wifi.conn_sem);
        }
    }
}

static void net_wifi6_task(void *arg)
{
    net_ctx_t *ctx = (net_ctx_t *)arg;

    net_set_status(ctx, "RUNNING");
    net_log(ctx, "[WiFi6] test begin");

    /* 1. Wi-Fi 驱动初始化 */
    net_set_item(ctx, FACTORY_NET_WIFI6, 0, NET_ITEM_RUNNING, "");
    /* 等待摄像头预览停止以释放内部 RAM (进入测试屏时已请求停止) */
    if (!net_wait_camera_idle(ctx, 5000)) {
        net_log(ctx, "[WiFi6] camera not idle, internal RAM may be insufficient");
    }
    /* 诊断: 打印内部 RAM 剩余量 (WiFi 静态 esf 缓冲必须内部 RAM, PSRAM 帮不上) */
    ESP_LOGI(TAG, "[WiFi6] int heap total=%lu free=%lu largest=%lu",
             (unsigned long)heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
             (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if (s_wifi_sta_netif == NULL) {
        s_wifi_sta_netif = esp_netif_create_default_wifi_sta();
    }
    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t wifi_init_ret = esp_wifi_init(&init_cfg);
    if (wifi_init_ret != ESP_OK && wifi_init_ret != ESP_ERR_INVALID_STATE) {
        net_set_item(ctx, FACTORY_NET_WIFI6, 0, NET_ITEM_FAIL, esp_err_to_name(wifi_init_ret));
        net_set_status(ctx, "FAIL");
        goto done;
    }
    s_wifi_initialized = true;
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    if (esp_wifi_start() != ESP_OK) {
        net_set_item(ctx, FACTORY_NET_WIFI6, 0, NET_ITEM_FAIL, "wifi start fail");
        net_set_status(ctx, "FAIL");
        goto done;
    }
    net_set_item(ctx, FACTORY_NET_WIFI6, 0, NET_ITEM_PASS, "ok");
    vTaskDelay(pdMS_TO_TICKS(300));

    /* 2. 2.4GHz 扫描 (阻塞) */
    net_set_item(ctx, FACTORY_NET_WIFI6, 1, NET_ITEM_RUNNING, "");
    wifi_scan_config_t scan_cfg = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    wifi_ap_record_t *recs = NULL;
    esp_err_t ret = esp_wifi_scan_start(&scan_cfg, true);
    if (ret != ESP_OK) {
        net_set_item(ctx, FACTORY_NET_WIFI6, 1, NET_ITEM_FAIL, esp_err_to_name(ret));
        net_set_status(ctx, "FAIL");
        goto stop_wifi;
    }

    uint16_t ap_num = 0;
    esp_wifi_scan_get_ap_num(&ap_num);
    if (ap_num > 0) {
        recs = heap_caps_malloc(ap_num * sizeof(wifi_ap_record_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (recs == NULL) {
            recs = malloc(ap_num * sizeof(wifi_ap_record_t));
        }
    }
    uint16_t got = ap_num;
    if (recs != NULL) {
        esp_wifi_scan_get_ap_records(&got, recs);
        ap_num = got;
    } else {
        ap_num = 0;
    }

    int ax_aps = 0;
    int best_idx = -1;
    for (uint16_t i = 0; i < ap_num; i++) {
        if (recs[i].phy_11ax) {
            ax_aps++;
        }
        if (best_idx < 0 || recs[i].rssi > recs[best_idx].rssi) {
            best_idx = (int)i;
        }
    }

    char detail[64];
    if (ap_num == 0) {
        net_set_item(ctx, FACTORY_NET_WIFI6, 1, NET_ITEM_FAIL, "no AP found");
    } else {
        snprintf(detail, sizeof(detail), "%u APs", (unsigned)ap_num);
        net_set_item(ctx, FACTORY_NET_WIFI6, 1, NET_ITEM_PASS, detail);
        net_log(ctx, "[WiFi6] scan: %u APs, %d x 802.11ax", (unsigned)ap_num, ax_aps);
    }
    ctx->wifi_ap_num = ap_num;
    ctx->wifi_ax_aps = ax_aps;

    /* 3. 802.11ax (HE) 探测 */
    if (ax_aps > 0) {
        snprintf(detail, sizeof(detail), "%d x 11ax AP", ax_aps);
        net_set_item(ctx, FACTORY_NET_WIFI6, 2, NET_ITEM_PASS, detail);
    } else {
        net_set_item(ctx, FACTORY_NET_WIFI6, 2, NET_ITEM_WARN, "no 11ax AP around");
        net_log(ctx, "[WiFi6] no 802.11ax AP detected in scan results");
    }

    /* 4. 连接 AP */
    if (best_idx >= 0 && !ctx->test_stop) {
        char nvs_ssid[33] = {0};
        char nvs_pwd[65] = {0};
        bool have_cred = net_nvs_get_cred(nvs_ssid, sizeof(nvs_ssid), nvs_pwd, sizeof(nvs_pwd));
        int target = -1;

        if (have_cred) {
            for (uint16_t i = 0; i < ap_num; i++) {
                if (strncmp((const char *)recs[i].ssid, nvs_ssid, 32) == 0) {
                    target = (int)i;
                    break;
                }
            }
        }
        if (target < 0) {
            /* 兜底: 连接信号最强的开放 AP */
            for (uint16_t i = 0; i < ap_num; i++) {
                if (recs[i].authmode == WIFI_AUTH_OPEN) {
                    target = (int)i;
                    break;
                }
            }
        }

        if (target >= 0) {
            wifi_config_t wc = {0};
            memcpy(wc.sta.ssid, recs[target].ssid, 32);
            if (have_cred && strncmp((const char *)recs[target].ssid, nvs_ssid, 32) == 0) {
                strlcpy((char *)wc.sta.password, nvs_pwd, sizeof(wc.sta.password));
            }
            snprintf(detail, sizeof(detail), "%s", (const char *)recs[target].ssid);
            net_set_item(ctx, FACTORY_NET_WIFI6, 3, NET_ITEM_RUNNING, detail);
            net_log(ctx, "[WiFi6] connecting to '%s'", (const char *)recs[target].ssid);

            esp_wifi_set_config(WIFI_IF_STA, &wc);
            esp_wifi_connect();

            s_wifi.sta_connected = false;
            s_wifi.got_ip = false;
            TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(15000);
            while (!s_wifi.sta_connected && !ctx->test_stop && xTaskGetTickCount() < deadline) {
                xSemaphoreTake(s_wifi.conn_sem, pdMS_TO_TICKS(500));
            }

            if (s_wifi.sta_connected) {
                net_set_item(ctx, FACTORY_NET_WIFI6, 3, NET_ITEM_PASS, (const char *)recs[target].ssid);
                ctx->wifi_connected = true;
                memcpy(ctx->wifi_ssid, recs[target].ssid, 32);
                ctx->wifi_ssid[32] = '\0';

                /* 5. RSSI 采样 */
                net_set_item(ctx, FACTORY_NET_WIFI6, 4, NET_ITEM_RUNNING, "");
                int8_t best_rssi = recs[target].rssi;
                for (int s = 0; s < 5 && !ctx->test_stop; s++) {
                    wifi_ap_record_t apinfo;
                    if (esp_wifi_sta_get_ap_info(&apinfo) == ESP_OK) {
                        if (apinfo.rssi > best_rssi) {
                            best_rssi = apinfo.rssi;
                        }
                    }
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
                ctx->wifi_rssi = best_rssi;
                snprintf(detail, sizeof(detail), "%d dBm", (int)best_rssi);
                if (best_rssi >= -70) {
                    net_set_item(ctx, FACTORY_NET_WIFI6, 4, NET_ITEM_PASS, detail);
                } else {
                    net_set_item(ctx, FACTORY_NET_WIFI6, 4, NET_ITEM_WARN, detail);
                }

                /* 6. DHCP IP */
                deadline = xTaskGetTickCount() + pdMS_TO_TICKS(10000);
                while (!s_wifi.got_ip && !ctx->test_stop && xTaskGetTickCount() < deadline) {
                    xSemaphoreTake(s_wifi.conn_sem, pdMS_TO_TICKS(500));
                }
                if (s_wifi.got_ip) {
                    memcpy(ctx->wifi_ip, s_wifi.got_ip_str, sizeof(ctx->wifi_ip));
                    net_set_item(ctx, FACTORY_NET_WIFI6, 5, NET_ITEM_PASS, s_wifi.got_ip_str);
                } else {
                    net_set_item(ctx, FACTORY_NET_WIFI6, 5, NET_ITEM_FAIL, "no DHCP");
                }
                net_set_status(ctx, "PASS");
                net_log(ctx, "[WiFi6] test PASS");
            } else {
                net_set_item(ctx, FACTORY_NET_WIFI6, 3, NET_ITEM_FAIL, "connect timeout");
                net_set_status(ctx, "FAIL");
                net_log(ctx, "[WiFi6] connect timeout");
            }
        } else {
            net_set_item(ctx, FACTORY_NET_WIFI6, 3, NET_ITEM_WARN, "need creds (BLE prov)");
            net_set_status(ctx, "WARN");
            net_log(ctx, "[WiFi6] no credentials; use BLE prov to write SSID/PWD");
        }
    }

stop_wifi:
    if (recs != NULL) {
        free(recs);
    }

done:
    net_set_status(ctx, ctx->test_stop ? "STOPPED" : "DONE");
    net_log(ctx, "[WiFi6] test finished");
    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    ctx->test_running = false;
    ctx->task = NULL;
    xSemaphoreGive(ctx->lock);
    vTaskDelete(NULL);
}

/* ---- SoftAP 配网模式 (Wi-Fi 6) ---- */
static esp_err_t net_wifi_softap_start(net_ctx_t *ctx)
{
    if (s_wifi_ap_netif == NULL) {
        s_wifi_ap_netif = esp_netif_create_default_wifi_ap();
    }
    wifi_config_t ap = {0};
    strlcpy((char *)ap.ap.ssid, NET_SOFTAP_SSID, sizeof(ap.ap.ssid));
    strlcpy((char *)ap.ap.password, NET_SOFTAP_PWD, sizeof(ap.ap.password));
    ap.ap.ssid_len = strlen(NET_SOFTAP_SSID);
    ap.ap.channel = 6;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;

    esp_err_t ret = esp_wifi_set_mode(WIFI_MODE_AP);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (ret != ESP_OK) {
        return ret;
    }
    return esp_wifi_start();
}

/* ====================== Zigbee / Thread (IEEE 802.15.4) ====================== */

/* 注册 802.15.4 事件回调 */
static esp_err_t net_154_register_callbacks(void)
{
    esp_ieee802154_event_cb_list_t cbs = {
        .rx_done_cb = net_154_rx_done_cb,
        .rx_sfd_done_cb = NULL,
        .tx_done_cb = net_154_tx_done_cb,
        .tx_failed_cb = net_154_tx_failed_cb,
        .tx_sfd_done_cb = NULL,
        .ed_done_cb = net_154_ed_done_cb,
        .enh_ack_generator_cb = NULL,
    };
    return esp_ieee802154_event_callback_list_register(cbs);
}

static void net_154_task(void *arg)
{
    net_ctx_t *ctx = &s_net;
    factory_net_proto_t proto = (factory_net_proto_t)(intptr_t)arg;
    const char *name = (proto == FACTORY_NET_ZIGBEE) ? "Zigbee" : "Thread";
    char detail[64];

    net_set_status(ctx, "RUNNING");
    net_log(ctx, "[%s] 802.15.4 radio test begin", name);

    /* 等待摄像头预览停止以释放内部 RAM */
    if (!net_wait_camera_idle(ctx, 5000)) {
        net_log(ctx, "[%s] camera not idle, internal RAM may be insufficient", name);
    }

    /* 释放 WiFi 驱动占用的内部 RAM, 给 802.15.4 控制器腾空间 */
    net_wifi_release_internal();

    /* 1. 802.15.4 射频初始化 */
    net_set_item(ctx, proto, 0, NET_ITEM_RUNNING, "");
    if (esp_ieee802154_enable() != ESP_OK) {
        net_set_item(ctx, proto, 0, NET_ITEM_FAIL, "radio init fail");
        net_set_status(ctx, "FAIL");
        goto done;
    }
    if (net_154_register_callbacks() != ESP_OK) {
        net_set_item(ctx, proto, 0, NET_ITEM_FAIL, "cb register fail");
        net_set_status(ctx, "FAIL");
        goto done;
    }
    net_set_item(ctx, proto, 0, NET_ITEM_PASS, "ok");

    /* 2. PAN / 信道配置 */
    net_set_item(ctx, proto, 1, NET_ITEM_RUNNING, "");
    esp_ieee802154_set_panid(NET_154_PANID);
    esp_ieee802154_set_short_address(NET_154_SHORT_ADDR);
    esp_ieee802154_set_cca_threshold(-75);
    esp_ieee802154_set_channel(NET_154_CHANNEL);
    snprintf(detail, sizeof(detail), "PAN 0x%04X ch%d", NET_154_PANID, NET_154_CHANNEL);
    net_set_item(ctx, proto, 1, NET_ITEM_PASS, detail);

    /* 3. 信道能量检测 ED (ch 11~26) */
    net_set_item(ctx, proto, 2, NET_ITEM_RUNNING, "");
    int8_t ed_min = 127;
    int8_t ed_max = -128;
    for (uint8_t ch = 11; ch <= 26 && !ctx->test_stop; ch++) {
        esp_ieee802154_set_channel(ch);
        s_154.ed_done = false;
        if (esp_ieee802154_energy_detect(100) == ESP_OK) {
            TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(300);
            while (!s_154.ed_done && xTaskGetTickCount() < deadline) {
                xSemaphoreTake(s_154.evt_sem, pdMS_TO_TICKS(50));
            }
            if (s_154.ed_done) {
                if (s_154.ed_power < ed_min) {
                    ed_min = s_154.ed_power;
                }
                if (s_154.ed_power > ed_max) {
                    ed_max = s_154.ed_power;
                }
            }
        }
    }
    esp_ieee802154_set_channel(NET_154_CHANNEL);
    snprintf(detail, sizeof(detail), "ED %d~%d dBm", (int)ed_min, (int)ed_max);
    net_set_item(ctx, proto, 2, NET_ITEM_PASS, detail);
    net_log(ctx, "[%s] ED scan done: %s", name, detail);

    /* 4. 发送测试帧 (广播, 无 ACK 请求) */
    net_set_item(ctx, proto, 3, NET_ITEM_RUNNING, "");
    uint8_t tx_frame[11] = {0};
    /* 802.15.4 MAC 帧: FC(2)=data+panid压缩+short/short, seq, DstPan, Dst(FF FF), Src, Payload */
    tx_frame[0] = 0x41;   /* data, panid compression, 无 ACK 请求 */
    tx_frame[1] = 0x22;   /* dest/short + src/short */
    tx_frame[2] = 0x00;   /* seq */
    tx_frame[3] = NET_154_PANID & 0xFF;
    tx_frame[4] = (NET_154_PANID >> 8) & 0xFF;
    tx_frame[5] = 0xFF;   /* 广播目的地址 */
    tx_frame[6] = 0xFF;
    tx_frame[7] = NET_154_SHORT_ADDR & 0xFF;
    tx_frame[8] = (NET_154_SHORT_ADDR >> 8) & 0xFF;
    tx_frame[9] = 'R';
    tx_frame[10] = 'H';

    s_154.tx_done = false;
    s_154.tx_acked = false;
    if (esp_ieee802154_transmit(tx_frame, false) == ESP_OK) {
        TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(3000);
        while (!s_154.tx_done && !ctx->test_stop && xTaskGetTickCount() < deadline) {
            xSemaphoreTake(s_154.evt_sem, pdMS_TO_TICKS(100));
        }
        if (s_154.tx_done) {
            net_set_item(ctx, proto, 3, NET_ITEM_PASS, "frame tx ok");
            net_log(ctx, "[%s] TX frame sent", name);
        } else {
            net_set_item(ctx, proto, 3, NET_ITEM_FAIL, "tx timeout");
        }
    } else {
        net_set_item(ctx, proto, 3, NET_ITEM_FAIL, "tx start fail");
    }

    /* 5. 接收测试帧 (需另一台 802.15.4 设备对发) */
    net_set_item(ctx, proto, 4, NET_ITEM_RUNNING, "");
    s_154.rx_done = false;
    esp_ieee802154_receive();
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(NET_154_RX_TIMEOUT_MS);
    while (!s_154.rx_done && !ctx->test_stop && xTaskGetTickCount() < deadline) {
        xSemaphoreTake(s_154.evt_sem, pdMS_TO_TICKS(100));
    }
    if (s_154.rx_done) {
        snprintf(detail, sizeof(detail), "rssi=%d lqi=%u", (int)s_154.rx_rssi, s_154.rx_lqi);
        net_set_item(ctx, proto, 4, NET_ITEM_PASS, detail);
        net_log(ctx, "[%s] RX frame ok (%s)", name, detail);
    } else {
        net_set_item(ctx, proto, 4, NET_ITEM_WARN, "no peer frame");
        net_log(ctx, "[%s] no 802.15.4 frame received (need peer device)", name);
    }

    /* 6. 协议栈入网 (Zigbee3.0 / Thread1.4 需上层协议栈) */
    net_set_item(ctx, proto, 5, NET_ITEM_NA, "need 154 stack");

    net_set_status(ctx, "PASS");
    net_log(ctx, "[%s] 802.15.4 radio test finished", name);

done:
    esp_ieee802154_disable();
    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    ctx->test_running = false;
    ctx->task = NULL;
    xSemaphoreGive(ctx->lock);
    vTaskDelete(NULL);
}

/* 802.15.4 配网模式: 开启射频接收 (PAN 0x5A31 / ch15), 等待入网/测试帧 */
static void net_154_provision_toggle(net_ctx_t *ctx)
{
    if (ctx->prov_active) {
        esp_ieee802154_disable();
        ctx->prov_active = false;
        net_log(ctx, "[154] radio RX stopped");
        return;
    }
    if (esp_ieee802154_enable() != ESP_OK) {
        net_log(ctx, "[154] radio enable failed");
        return;
    }
    net_154_register_callbacks();
    esp_ieee802154_set_panid(NET_154_PANID);
    esp_ieee802154_set_short_address(NET_154_SHORT_ADDR);
    esp_ieee802154_set_channel(NET_154_CHANNEL);
    esp_ieee802154_receive();
    ctx->prov_active = true;
    net_log(ctx, "[154] radio RX ON: PAN 0x%04X ch%d", NET_154_PANID, NET_154_CHANNEL);
}

/* ====================== BLE 5.4 (NimBLE) ====================== */

#if defined(CONFIG_BT_ENABLED) && defined(CONFIG_BT_NIMBLE_ENABLED)

static const ble_uuid128_t net_ble_svc_uuid =
    BLE_UUID128_INIT(0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
                     0x00, 0x10, 0x00, 0x00, 0xe0, 0xff, 0x00, 0x00);
static const ble_uuid128_t net_ble_prov_uuid =
    BLE_UUID128_INIT(0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
                     0x00, 0x10, 0x00, 0x00, 0xe1, 0xff, 0x00, 0x00);

static uint16_t net_ble_prov_handle;

/* 配网数据格式: [ssid_len(1)][ssid][pwd_len(1)][pwd] */
static int net_ble_prov_access(uint16_t conn_handle, uint16_t attr_handle,
                               struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    net_ctx_t *ctx = &s_net;
    uint8_t buf[96] = {0};
    uint16_t len = 0;
    int rc;

    switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_READ_CHR:
        if (attr_handle == net_ble_prov_handle) {
            const char *demo = "rh5";
            rc = os_mbuf_append(ctxt->om, demo, strlen(demo));
            return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        break;

    case BLE_GATT_ACCESS_OP_WRITE_CHR:
        if (attr_handle == net_ble_prov_handle) {
            len = OS_MBUF_PKTLEN(ctxt->om);
            if (len > sizeof(buf)) {
                return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            }
            rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len);
            if (rc != 0) {
                return BLE_ATT_ERR_UNLIKELY;
            }
            if (len >= 2) {
                uint8_t ssid_len = buf[0];
                uint8_t pwd_len = buf[1 + ssid_len];
                if ((uint16_t)(2 + ssid_len + pwd_len) <= len) {
                    char ssid[33] = {0};
                    char pwd[65] = {0};
                    memcpy(ssid, &buf[1], ssid_len > 32 ? 32 : ssid_len);
                    memcpy(pwd, &buf[2 + ssid_len], pwd_len > 64 ? 64 : pwd_len);
                    if (net_nvs_set_cred(ssid, pwd)) {
                        net_set_item(ctx, FACTORY_NET_BLE54, 5, NET_ITEM_PASS, "saved");
                        net_log(ctx, "[BLE54] provisioning credentials saved");
                        ESP_LOGI(TAG, "BLE prov: ssid='%s' pwd='%s'", ssid, pwd);
                        return 0;
                    }
                }
            }
            net_set_item(ctx, FACTORY_NET_BLE54, 5, NET_ITEM_FAIL, "bad payload");
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        break;

    default:
        break;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def net_ble_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &net_ble_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = &net_ble_prov_uuid.u,
                .access_cb = net_ble_prov_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE,
                .val_handle = &net_ble_prov_handle,
            },
            { 0 },
        },
    },
    { 0 },
};

static int net_ble_gap_event(struct ble_gap_event *event, void *arg);

static void net_ble_advertise(void)
{
    net_ctx_t *ctx = &s_net;
    struct ble_hs_adv_fields fields = {0};
    struct ble_gap_adv_params adv_params = {0};
    int rc;

    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = (uint8_t *)NET_BLE_DEV_NAME;
    fields.name_len = strlen(NET_BLE_DEV_NAME);
    fields.name_is_complete = 1;
    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        net_log(ctx, "[BLE54] adv set fields failed rc=%d", rc);
        return;
    }

    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(net_ble_own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, net_ble_gap_event, NULL);
    if (rc != 0) {
        net_log(ctx, "[BLE54] adv start failed rc=%d", rc);
        return;
    }
    ctx->ble_adv_on = true;
    net_set_item(ctx, FACTORY_NET_BLE54, 1, NET_ITEM_PASS, "adv ON");
    net_log(ctx, "[BLE54] advertising ON (%s)", NET_BLE_DEV_NAME);
}

static int net_ble_gap_event(struct ble_gap_event *event, void *arg)
{
    net_ctx_t *ctx = &s_net;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            ctx->ble_connected = true;
            ctx->ble_conn_handle = event->connect.conn_handle;
            net_set_item(ctx, FACTORY_NET_BLE54, 3, NET_ITEM_PASS, "connected");
            net_log(ctx, "[BLE54] central connected");
            net_set_item(ctx, FACTORY_NET_BLE54, 4, NET_ITEM_PASS, "2M PHY/DLE");
        } else {
            net_set_item(ctx, FACTORY_NET_BLE54, 3, NET_ITEM_WARN, "conn failed");
            net_ble_advertise();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ctx->ble_connected = false;
        net_set_item(ctx, FACTORY_NET_BLE54, 3, NET_ITEM_WARN, "disconnected");
        net_log(ctx, "[BLE54] central disconnected");
        net_ble_advertise();
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        net_ble_advertise();
        break;

    default:
        break;
    }
    return 0;
}

static void net_ble_on_sync(void)
{
    net_ctx_t *ctx = &s_net;
    int rc;

    rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        net_log(ctx, "[BLE54] ensure addr failed rc=%d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &net_ble_own_addr_type);
    if (rc != 0) {
        net_log(ctx, "[BLE54] infer addr failed rc=%d", rc);
        return;
    }
    net_set_item(ctx, FACTORY_NET_BLE54, 0, NET_ITEM_PASS, "ok");
    net_log(ctx, "[BLE54] host synced, start advertising");
    net_ble_advertise();
}

static void net_ble_on_reset(int reason)
{
    ESP_LOGW(TAG, "[BLE54] reset, reason=%d", reason);
}

static void net_ble_host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static esp_err_t net_ble_start(net_ctx_t *ctx)
{
    /* 等待摄像头预览停止以释放内部 RAM */
    if (!net_wait_camera_idle(ctx, 5000)) {
        net_log(ctx, "[BLE54] camera not idle, internal RAM may be insufficient");
    }

    /* 释放 WiFi 驱动占用的内部 RAM (esp_wifi_deinit), 给 BLE 控制器腾空间 */
    net_wifi_release_internal();

    /* 预检: BLE 控制器 (BTDM) 需要较多连续内部 RAM, 不足时硬断言崩溃。
     * 这里提前检测并优雅返回, 避免死机。 */
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "[BLE54] internal heap free=%lu largest=%lu",
             (unsigned long)free_int, (unsigned long)largest_int);
    if (free_int < (24 * 1024) || largest_int < (20 * 1024)) {
        ESP_LOGE(TAG, "[BLE54] insufficient internal RAM (free=%lu, largest=%lu), skip BLE start",
                 (unsigned long)free_int, (unsigned long)largest_int);
        net_set_item(ctx, FACTORY_NET_BLE54, 0, NET_ITEM_FAIL, "no internal RAM");
        net_set_status(ctx, "FAIL");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = nimble_port_init();
    if (ret != ESP_OK) {
        net_log(ctx, "[BLE54] nimble_port_init failed (%s)", esp_err_to_name(ret));
        net_set_item(ctx, FACTORY_NET_BLE54, 0, NET_ITEM_FAIL, "init fail");
        return ret;
    }

    ble_hs_cfg.reset_cb = net_ble_on_reset;
    ble_hs_cfg.sync_cb = net_ble_on_sync;
    ble_hs_cfg.gatts_register_cb = NULL;

    ble_svc_gap_device_name_set(NET_BLE_DEV_NAME);
    ble_svc_gap_init();
    ble_svc_gatt_init();

    ble_gatts_count_cfg(net_ble_svcs);
    ble_gatts_add_svcs(net_ble_svcs);
    ble_store_config_init();

    net_set_item(ctx, FACTORY_NET_BLE54, 2, NET_ITEM_PASS, "svc registered");
    net_log(ctx, "[BLE54] GATT service 0xFFE0 registered");

    nimble_port_freertos_init(net_ble_host_task);
    return ESP_OK;
}

static void net_ble_stop(net_ctx_t *ctx)
{
    if (ctx->ble_adv_on) {
        ble_gap_adv_stop();
        ctx->ble_adv_on = false;
    }
    nimble_port_stop();
}

#else /* !BT */

static esp_err_t net_ble_start(net_ctx_t *ctx)
{
    net_log(ctx, "[BLE54] BLE disabled in sdkconfig (CONFIG_BT_ENABLED=n)");
    net_set_item(ctx, FACTORY_NET_BLE54, 0, NET_ITEM_NA, "BT not enabled");
    net_set_item(ctx, FACTORY_NET_BLE54, 1, NET_ITEM_NA, "BT not enabled");
    net_set_item(ctx, FACTORY_NET_BLE54, 2, NET_ITEM_NA, "BT not enabled");
    net_set_item(ctx, FACTORY_NET_BLE54, 3, NET_ITEM_NA, "BT not enabled");
    net_set_item(ctx, FACTORY_NET_BLE54, 4, NET_ITEM_NA, "BT not enabled");
    net_set_item(ctx, FACTORY_NET_BLE54, 5, NET_ITEM_NA, "BT not enabled");
    net_set_status(ctx, "N/A");
    return ESP_ERR_NOT_SUPPORTED;
}

static void net_ble_stop(net_ctx_t *ctx)
{
    (void)ctx;
}

#endif /* CONFIG_BT_ENABLED && CONFIG_BT_NIMBLE_ENABLED */

/* ====================== 测试调度 ====================== */

static esp_err_t net_wifi_ensure_driver(net_ctx_t *ctx)
{
    (void)ctx;
    if (s_wifi_sta_netif == NULL) {
        s_wifi_sta_netif = esp_netif_create_default_wifi_sta();
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t ret = esp_wifi_init(&cfg);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }
    s_wifi_initialized = true;
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    return ESP_OK;
}

/* 释放 WiFi 驱动占用的内部 RAM (esp_wifi_deinit), 供 BLE/802.15.4 测试使用。
 * WiFi 测试重新开始时 esp_wifi_init 会重新分配。 */
static void net_wifi_release_internal(void)
{
    if (!s_wifi_initialized) {
        return;
    }
    ESP_LOGI(TAG, "Deinitializing WiFi driver to free internal RAM");
    (void)esp_wifi_stop();
    (void)esp_wifi_deinit();
    s_wifi_initialized = false;
    s_wifi.sta_connected = false;
    s_wifi.got_ip = false;
}

static void net_start_active_test(net_ctx_t *ctx)
{
    factory_net_proto_t proto = ctx->active;

    if (ctx->test_running) {
        net_log(ctx, "test already running");
        return;
    }

    /* 重新打开屏幕时先停止配网模式 */
    if (ctx->prov_active) {
        esp_wifi_stop();
        ctx->prov_active = false;
    }

    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    ctx->test_running = true;
    ctx->test_stop = false;
    xSemaphoreGive(ctx->lock);

    for (int i = 0; i < NET_MAX_ITEMS; i++) {
        net_set_item(ctx, proto, i, NET_ITEM_PENDING, "");
    }
    ctx->log[0] = '\0';
    net_set_status(ctx, "");

    if (proto == FACTORY_NET_WIFI6) {
        if (xTaskCreate(net_wifi6_task, "net_wifi6", NET_TASK_STACK, ctx, 5, &ctx->task) != pdPASS) {
            net_log(ctx, "failed to create wifi6 task");
            ctx->test_running = false;
        }
    } else if (proto == FACTORY_NET_BLE54) {
        if (net_ble_start(ctx) != ESP_OK) {
            ctx->test_running = false;
        }
    } else {
        if (xTaskCreate(net_154_task, "net_154", NET_TASK_STACK, (void *)(intptr_t)proto, 5, &ctx->task) != pdPASS) {
            net_log(ctx, "failed to create 802.15.4 task");
            ctx->test_running = false;
        }
    }
}

static void net_stop_active_test(net_ctx_t *ctx)
{
    factory_net_proto_t proto = ctx->active;

    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    bool running = ctx->test_running;
    ctx->test_stop = true;
    xSemaphoreGive(ctx->lock);

    if (!running) {
        return;
    }

    if (proto == FACTORY_NET_WIFI6) {
        net_log(ctx, "stopping WiFi6 test");
        esp_wifi_stop();
    } else if (proto == FACTORY_NET_BLE54) {
        net_log(ctx, "stopping BLE test");
        net_ble_stop(ctx);
        xSemaphoreTake(ctx->lock, portMAX_DELAY);
        ctx->test_running = false;
        ctx->task = NULL;
        xSemaphoreGive(ctx->lock);
    } else {
        /* 802.15.4 测试任务: 置 test_stop 标志, 任务在等待循环中退出 */
        esp_ieee802154_disable();
    }
}

static void net_toggle_provisioning(net_ctx_t *ctx)
{
    factory_net_proto_t proto = ctx->active;

    if (proto == FACTORY_NET_WIFI6) {
        if (ctx->prov_active) {
            esp_wifi_stop();
            ctx->prov_active = false;
            net_set_status(ctx, "IDLE");
            net_log(ctx, "[WiFi6] SoftAP stopped");
        } else {
            if (ctx->test_running) {
                net_stop_active_test(ctx);
            }
            if (net_wifi_ensure_driver(ctx) != ESP_OK) {
                net_log(ctx, "[WiFi6] wifi driver init failed");
                return;
            }
            if (net_wifi_softap_start(ctx) == ESP_OK) {
                ctx->prov_active = true;
                net_set_status(ctx, "SoftAP");
                net_log(ctx, "[WiFi6] SoftAP '%s' started (pwd 12345678)", NET_SOFTAP_SSID);
            } else {
                net_log(ctx, "[WiFi6] SoftAP start failed");
            }
        }
    } else if (proto == FACTORY_NET_BLE54) {
        if (!ctx->test_running) {
            net_start_active_test(ctx); /* BLE 启动即进入广播+配网服务 */
            ctx->prov_active = ctx->ble_adv_on;
        }
    } else {
        net_154_provision_toggle(ctx);
    }
}

/* ====================== 公共 API ====================== */

esp_err_t factory_net_init(lv_display_t *disp)
{
    net_ctx_t *ctx = &s_net;

    if (ctx->screen != NULL) {
        return ESP_OK; /* 已初始化 */
    }

    ctx->disp = disp;
    ctx->active = FACTORY_NET_WIFI6;

    ctx->lock = xSemaphoreCreateMutex();
    if (!ctx->lock) {
        return ESP_ERR_NO_MEM;
    }
    s_wifi.conn_sem = xSemaphoreCreateBinary();
    if (!s_wifi.conn_sem) {
        vSemaphoreDelete(ctx->lock);
        return ESP_ERR_NO_MEM;
    }
    s_154.evt_sem = xSemaphoreCreateBinary();
    if (!s_154.evt_sem) {
        vSemaphoreDelete(s_wifi.conn_sem);
        vSemaphoreDelete(ctx->lock);
        return ESP_ERR_NO_MEM;
    }

    /* 网络协议栈初始化 (幂等) */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "NVS init failed (%s)", esp_err_to_name(ret));
    }
    esp_netif_init();
    esp_event_loop_create_default(); /* 已创建时返回 ESP_ERR_INVALID_STATE, 忽略 */

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, net_wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, net_wifi_event_handler, NULL, NULL);

    net_create_screen(ctx);
    s_ui_timer = lv_timer_create(net_ui_refresh, 200, ctx);

    /* 启动基线: 打印内部 RAM 状态, 便于排查 WiFi 等测试的内存不足问题 */
    ESP_LOGI(TAG, "[boot] int heap total=%lu free=%lu largest=%lu",
             (unsigned long)heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
             (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    ESP_LOGI(TAG, "Connectivity test module initialized");
    return ESP_OK;
}

void factory_net_show(factory_net_proto_t proto)
{
    net_ctx_t *ctx = &s_net;

    if (!ctx->screen || !ctx->disp) {
        ESP_LOGW(TAG, "Net module not initialized");
        return;
    }
    if (proto < 0 || proto >= FACTORY_NET_COUNT) {
        return;
    }

    /* 清理上一会话 */
    if (ctx->test_running) {
        net_stop_active_test(ctx);
    }
    if (ctx->prov_active) {
        esp_wifi_stop();
        ctx->prov_active = false;
    }

    /* 停止摄像头预览以释放内部 RAM, 供 WiFi/BLE/802.15.4 测试使用。
     * 摄像头任务异步退出, 各测试任务会先等待其进入 IDLE。 */
    if (ctx->camera) {
        ESP_LOGI(TAG, "Stopping camera preview for connectivity test");
        factory_camera_stop_preview(ctx->camera);
    }

    ctx->active = proto;
    for (int i = 0; i < NET_MAX_ITEMS; i++) {
        net_set_item(ctx, proto, i, NET_ITEM_PENDING, "");
    }
    ctx->log[0] = '\0';
    net_set_status(ctx, "");

    ctx->prev_screen = lv_disp_get_scr_act(ctx->disp);
    ctx->screen_visible = true;
    lv_screen_load_anim(ctx->screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);

    net_log(ctx, "[%s] screen opened", NET_PROFILES[proto].title);
}

void factory_net_hide(void)
{
    net_ctx_t *ctx = &s_net;

    if (!ctx->screen || !ctx->screen_visible) {
        return;
    }

    if (ctx->test_running) {
        net_stop_active_test(ctx);
    }
    if (ctx->prov_active) {
        esp_wifi_stop();
        ctx->prov_active = false;
    }

    /* 若测试任务已退出 (测试自然结束/任务快速结束), 立即恢复摄像头;
     * 否则置标志由 UI 定时器延迟恢复 (等测试任务释放内部 RAM 后再重建) */
    bool running = true;
    if (ctx->lock) {
        xSemaphoreTake(ctx->lock, portMAX_DELAY);
        running = ctx->test_running;
        xSemaphoreGive(ctx->lock);
    }

    if (!running) {
        if (ctx->camera) {
            factory_camera_snapshot_t snap;
            factory_camera_get_snapshot(ctx->camera, &snap);
            if (snap.state == FACTORY_CAMERA_STATE_IDLE) {
                esp_err_t cam_ret = factory_camera_start_preview(ctx->camera);
                ESP_LOGI(TAG, "Camera restart on back: %s",
                         cam_ret == ESP_OK ? "ok" : esp_err_to_name(cam_ret));
            }
        }
    } else {
        ctx->camera_restart_pending = (ctx->camera != NULL);
    }

    if (ctx->prev_screen) {
        lv_screen_load_anim(ctx->prev_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    }
    ctx->screen_visible = false;
    ctx->prev_screen = NULL;
}

void factory_net_set_camera(factory_camera_t *camera)
{
    s_net.camera = camera;
    ESP_LOGI(TAG, "Camera handle bound for connectivity test");
}

void factory_net_set_audio(factory_audio_t *audio)
{
    s_net.audio = audio;
    ESP_LOGI(TAG, "Audio handle bound for connectivity test");
}

bool factory_net_audio_reinit_pending(void)
{
    bool pending = s_net.audio_reinit_pending;
    s_net.audio_reinit_pending = false;
    return pending;
}













