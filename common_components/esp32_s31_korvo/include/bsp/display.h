/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ESP32-S31-Korvo BSP display interface
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_lv_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @defgroup display Display
 *  @brief LCD and LVGL BSP API
 *  @{
 */

/* Panel: 4.3" 800x480 RGB module (南泰微 / Nantaixin LCD module with a Goodix
 * GT911 touch controller - see esp32_s31_korvo.h and the local component
 * esp_lcd_touch_gt911). Timings follow the panel vendor's own STM32F429
 * reference program
 * (WKS43WV048-WCT-GT1151_F429程序\WKS43189-GT1151_F429\HARDWARE\LCD\ltdc.c), whose
 * 800x480 branch is the only active one there:
 *   30MHz pixel clock (2026-11-24: 33 -> 30 to widen the per-line budget so the
 *   PSRAM-fed bounce buffer cannot underrun; refresh drops 64 -> ~58Hz),
 *   HSW/HBP/HFP = 48/88/40, VSW/VBP/VFP = 3/32/13
 *   -> 976x528 total, ~58Hz refresh.
 * Signal polarity is left at the ESP-IDF defaults, which match the vendor's LTDC
 * setup (HSPolarity/VSPolarity = active-low pulse -> idle high, PCPolarity = IPC
 * -> data clocked on PCLK falling edge, i.e. pclk_active_neg = true). */
#define BSP_LCD_H_RES                 (800)
#define BSP_LCD_V_RES                 (480)
#define BSP_LCD_PIXEL_CLOCK_HZ        (30 * 1000 * 1000)
#define BSP_LCD_DATA_WIDTH            (16)
#define BSP_LCD_BITS_PER_PIXEL        (16)

#define BSP_LCD_HSYNC_PULSE_WIDTH     (48)
#define BSP_LCD_HSYNC_BACK_PORCH      (88)
#define BSP_LCD_HSYNC_FRONT_PORCH     (40)
#define BSP_LCD_VSYNC_PULSE_WIDTH     (3)
#define BSP_LCD_VSYNC_BACK_PORCH      (32)
#define BSP_LCD_VSYNC_FRONT_PORCH     (168)   /* 单位: 行；[PROJECT TWEAK 2026-11-24]
                                              * 原值 13。只拉长 V 消隐把刷新率从
                                              * 30e6/(976*528)=58.2Hz 降到
                                              * 30e6/(976*683)=45.0Hz，PCLK/H 时序/
                                              * 采样沿全不变（相当于每帧多扫 155 行空行）。
                                              * 目的：bounce 读 PSRAM 从 44.7 降到
                                              * 34.6 MB/s，缓解与推理争用（docs §15.23
                                              * 方案 A / §15.25 P-1）。
                                              *
                                              * 注：2026-11-24 曾尝试再降到 40.0Hz
                                              * （本值 253，V total 768），但编译在
                                              * CMake 配置阶段僵死（连续 3 次无进展，
                                              * 非代码问题），实验未完成，已回滚到 168。
                                              * 若日后重试：改 253 -> 30e6/(976*768)
                                              * = 40.0 Hz，bounce 30.7 MB/s；风险是
                                              * 部分面板最低刷新率约 45~50Hz，低于此
                                              * 可能时序失锁（横纹/画面缓慢滚动）。 */

#define BSP_LCD_ROTATION_DEFAULT      ESP_LV_ADAPTER_ROTATE_0
#define BSP_LCD_TEAR_AVOID_MODE       ESP_LV_ADAPTER_TEAR_AVOID_MODE_DEFAULT_RGB

/**
 * @brief BSP display configuration
 */
typedef struct {
    esp_lv_adapter_rotation_t rotation;               /*!< LVGL display rotation */
    esp_lv_adapter_tear_avoid_mode_t tear_avoid_mode; /*!< LVGL/RGB tear avoidance mode */
    uint16_t buffer_height;                           /*!< LVGL draw buffer height, 0 uses adapter default */
    uint32_t task_stack_size;                         /*!< LVGL task stack size, 0 uses adapter default */
    bool enable_ppa_accel;                            /*!< Enable PPA acceleration, false uses adapter default */
    bool enable_touch;                                /*!< Enable GT911 touch registration */
} bsp_display_config_t;

#define BSP_DISPLAY_DEFAULT_CONFIG() {                                      \
    .rotation        = BSP_LCD_ROTATION_DEFAULT,                            \
    .tear_avoid_mode = BSP_LCD_TEAR_AVOID_MODE,                             \
    .buffer_height   = 0,                                                   \
    .task_stack_size = 0,                                                   \
    .enable_ppa_accel = false,                                              \
    .enable_touch    = true,                                                \
}

/**
 * @brief Create and initialize the RGB LCD panel.
 *
 * @param[in] config Display configuration. NULL selects BSP_DISPLAY_DEFAULT_CONFIG().
 * @param[out] ret_panel Returned RGB panel handle.
 *
 * @return ESP_OK on success, otherwise an ESP-IDF error code.
 */
esp_err_t bsp_display_new(const bsp_display_config_t *config, esp_lcd_panel_handle_t *ret_panel);

/**
 * @brief Initialize LCD and register it to esp_lvgl_adapter.
 *
 * @return LVGL display handle on success, NULL on failure.
 */
lv_display_t *bsp_display_start(void);

/**
 * @brief Initialize LCD and register it to esp_lvgl_adapter with custom configuration.
 *
 * @param[in] config Display configuration. NULL selects BSP_DISPLAY_DEFAULT_CONFIG().
 *
 * @return LVGL display handle on success, NULL on failure.
 */
lv_display_t *bsp_display_start_with_config(const bsp_display_config_t *config);

/**
 * @brief Get the LVGL display created by bsp_display_start().
 */
lv_display_t *bsp_display_get(void);

/**
 * @brief Get the RGB LCD panel handle created by the BSP.
 */
esp_lcd_panel_handle_t bsp_display_get_panel(void);

/**
 * @brief Create the GT911 touch controller used by the RGB 800x480 panel.
 *
 * Resets the controller with the INT level that latches its I2C address, probes
 * both strap candidates and hands the controller to esp_lcd_touch_gt911 (see the
 * Touch section of esp32_s31_korvo.c).
 *
 * @param[in] rotation Display rotation used for touch coordinate mapping.
 * @param[out] ret_touch Returned touch handle.
 *
 * @return ESP_OK on success, otherwise an ESP-IDF error code.
 */
esp_err_t bsp_touch_new(esp_lv_adapter_rotation_t rotation, esp_lcd_touch_handle_t *ret_touch);

/**
 * @brief Get the LVGL touch input device registered by bsp_display_start().
 */
lv_indev_t *bsp_display_get_input_dev(void);

/**
 * @brief Turn on LCD backlight if the control GPIO is available.
 */
esp_err_t bsp_display_backlight_on(void);

/**
 * @brief Turn off LCD backlight if the control GPIO is available.
 */
esp_err_t bsp_display_backlight_off(void);

/**
 * @brief Take the LVGL adapter lock before calling LVGL APIs.
 *
 * @param timeout_ms Timeout in milliseconds. Use -1 to wait forever.
 *
 * @return true if the lock was taken.
 */
bool bsp_display_lock(int32_t timeout_ms);

/**
 * @brief Release the LVGL adapter lock.
 */
void bsp_display_unlock(void);

/** @} */

#ifdef __cplusplus
}
#endif
