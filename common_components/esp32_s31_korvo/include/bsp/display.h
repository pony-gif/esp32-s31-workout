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
#define BSP_LCD_VSYNC_FRONT_PORCH     (168)   /* 单位: 行；[PROJECT TWEAK 2026-11-24 · 当前 45Hz]
                                              * 本板 800x480 面板实测的刷新率/可用性全表：
                                              *   13  -> 58.2 Hz  正常（bounce 44.7 MB/s）
                                              *   168 -> 45.0 Hz  正常  ← 当前值（34.6 MB/s）
                                              *   253 -> 40.0 Hz  正常（30.7 MB/s，面板下限）
                                              *   305 -> 37.5 Hz  【失锁】画面横纹/滚动
                                              *   509 -> 30.0 Hz  【失锁】
                                              * 取 45Hz 而非 40Hz 的理由：40Hz 虽可用，
                                              * 但已贴着面板最低刷新率边界；45Hz 离边界更远，
                                              * 长期/温度变化下时序余量更大。代价是 bounce
                                              * 比 40Hz 多 3.9 MB/s（net avg 217 -> 234ms）。
                                              * 需要性能时可改 253(40Hz)；不要调到 >=305。 */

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

/**************************************************************************************************
 * Touch: INT-gated read diagnostics
 *
 * The GT911 driver skips the I2C transaction entirely while its INT line says "no report pending"
 * (a low INT means nothing new), with a 500 ms watchdog that forces one real read. This struct is
 * what bsp_touch_int_stats() reports, so the periodic usage log can show how much bus traffic the
 * gate removed.
 **************************************************************************************************/
typedef struct {
    uint32_t skipped;     /*!< Reads not issued: INT said "idle" */
    uint32_t reads;       /*!< Reads actually issued */
    uint32_t forced;      /*!< Reads issued by the 500 ms watchdog */
    int      int_level;   /*!< INT level at the time of the call (-1 = no INT pin) */
} bsp_touch_int_stats_t;

/**
 * @brief Read the INT-gate counters of the GT911 driver.
 *
 * @param[out] out  Destination (must not be NULL)
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE when the touch is not initialized
 */
esp_err_t bsp_touch_int_stats(bsp_touch_int_stats_t *out);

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
