/*
 * factory_demo_net.h - 无线连接功能测试模块 (Wi-Fi 6 / BLE 5.4 / Zigbee / Thread)
 *
 * 在工厂测试主界面点击 header 上的 wifi6 / BLE5.4 / Zigbee / Thread 按钮后，
 * 本模块负责:
 *   - 加载对应协议的"配网 + 功能测试"全屏 UI
 *   - 启动/停止该协议的功能测试
 *   - 显示测试项清单 (PASS/FAIL/RUN/WARN/N/A) 与运行日志
 *
 * 作者: Espressif Systems
 */

#pragma once

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 连接测试协议枚举 */
typedef enum {
    FACTORY_NET_WIFI6 = 0,   /* Wi-Fi 6 (802.11ax) */
    FACTORY_NET_BLE54,       /* BLE 5.4 */
    FACTORY_NET_ZIGBEE,      /* Zigbee (802.15.4) */
    FACTORY_NET_THREAD,      /* Thread (802.15.4) */
    FACTORY_NET_COUNT
} factory_net_proto_t;

/**
 * @brief 初始化连接测试模块 (创建测试 UI 屏幕、注册事件处理)
 * @param disp LVGL display 句柄 (由 bsp_display_start_with_config 返回)
 * @return ESP_OK / ESP_FAIL
 */
esp_err_t factory_net_init(lv_display_t *disp);

/**
 * @brief 绑定摄像头句柄。进入连接测试屏时本模块会停止摄像头预览以释放
 *        内部 RAM (否则 esp_wifi_init 等会因内部 RAM 不足而失败)，退出时恢复。
 * @param camera factory_camera_t* (main.c 传入 &app.camera)
 */
struct factory_camera_t;
void factory_net_set_camera(struct factory_camera_t *camera);

/**
 * @brief 绑定音频句柄。进入连接测试屏时释放音频 I2S DMA (内部 RAM)，退出后恢复。
 * @param audio factory_audio_t* (main.c 传入 &app.audio)
 */
struct factory_audio_t;
void factory_net_set_audio(struct factory_audio_t *audio);

/**
 * @brief 查询连接测试是否重建过音频 (I2S DMA 被释放后重新初始化, 句柄已变化)。
 * 返回 true 时调用方应丢弃缓存的音频句柄 (例如重置音乐播放器)。查询后自动清除。
 */
bool factory_net_audio_reinit_pending(void);

/**
 * @brief 显示指定协议的测试/配网屏幕 (必须在 LVGL 线程中调用)
 * @param proto 协议枚举
 */
void factory_net_show(factory_net_proto_t proto);

/**
 * @brief 隐藏测试屏幕并恢复之前的屏幕 (必须在 LVGL 线程中调用)
 */
void factory_net_hide(void);

#ifdef __cplusplus
}
#endif
