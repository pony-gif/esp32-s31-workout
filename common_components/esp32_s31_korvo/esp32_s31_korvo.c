/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "bsp_adc_calibration.h"
#include "bsp/esp32_s31_korvo.h"
#include "button_interface.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/sdmmc_host.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_cam_ctlr_dvp.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_lcd_touch_gt1151.h"
#include "esp_log.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "linux/videodev2.h"
#include "led_strip.h"

static const char *TAG = "S31-Korvo";

static esp_lcd_panel_handle_t s_lcd_panel;
static bsp_display_config_t s_lcd_config;
static bool s_lcd_config_valid;
static lv_display_t *s_lvgl_display;
static i2c_master_bus_handle_t s_i2c_bus;
static esp_lcd_touch_handle_t s_touch;
/* Panel IO of the GT1151 driver (it owns its own I2C device, unlike the GT911 one). */
static esp_lcd_panel_io_handle_t s_touch_io;
/* Output range the GT911 carries in its own panel config (0 = it reported none). */
static uint16_t s_touch_range_x;
static uint16_t s_touch_range_y;
static bool s_touch_range_valid;
static lv_indev_t *s_touch_indev;
static i2s_chan_handle_t s_audio_tx_chan;
static i2s_chan_handle_t s_audio_rx_chan;
static const audio_codec_data_if_t *s_audio_data_if;

/* Button ADC ladder on GPIO42 / ADC1_CH0_N (BT_ARRAY_ADC). */
static const uint16_t s_button_voltage_center_mv[BSP_BUTTON_NUM] = {
    [BSP_BUTTON_VOLUP] = 380,
    [BSP_BUTTON_VOLDOWN] = 820,
    [BSP_BUTTON_MODE] = 1340,
    [BSP_BUTTON_SET] = 1870,
};
static const uint16_t s_button_idle_voltage_mv = 2000;

#define BSP_BUTTON_ADC_SAMPLE_COUNT (4)

typedef struct {
    button_driver_t base;
    uint8_t index;
    uint16_t min_mv;
    uint16_t max_mv;
} bsp_adc_button_t;

static adc_oneshot_unit_handle_t s_button_adc_handle;
static bool s_button_adc_initialized;
static bsp_adc_button_t s_button_driver[BSP_BUTTON_NUM];
static led_strip_handle_t s_led_strip;
static sdmmc_card_t *s_sdcard;
static const char *s_sdcard_mount_point = BSP_SDCARD_MOUNT_POINT;
static bool s_sdcard_power_gpio_initialized;

struct bsp_camera_t {
    void *video_buffer[BSP_CAMERA_BUFFER_COUNT];
    size_t video_buffer_length[BSP_CAMERA_BUFFER_COUNT];
    uint32_t frame_size;
    bool started;
    bool first_frame_logged;
    bool video_initialized;
    int video_fd;
    bsp_camera_config_t config;
    bsp_camera_format_t format;
    struct v4l2_buffer dqbuf;
};

/* ==========================================================================
 * Private Functions
 * ========================================================================== */

static bsp_display_config_t bsp_display_get_default_config(void)
{
    const bsp_display_config_t config = BSP_DISPLAY_DEFAULT_CONFIG();
    return config;
}

/* Pads already turned into plain GPIO outputs by bsp_config_output_gpio(). */
static uint64_t s_output_gpio_configured_mask;

static esp_err_t bsp_config_output_gpio(gpio_num_t gpio_num, int level)
{
    if (gpio_num == GPIO_NUM_NC) {
        return ESP_OK;
    }

    /* gpio_config() reserves the pad, and calling it a second time on a pad that
     * is already configured as an output makes the GPIO driver log
     * "conflict found for GPIO[n]" (see esp_gpio_reserve() in gpio.c).
     * bsp_display_new() switches the backlight off and on again, so configure a
     * pad only once and just update its level on later calls. */
    if (!(s_output_gpio_configured_mask & BIT64(gpio_num))) {
        const gpio_config_t config = {
            .pin_bit_mask = BIT64(gpio_num),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };

        ESP_RETURN_ON_ERROR(gpio_config(&config), TAG, "configure GPIO %d failed", (int)gpio_num);
        s_output_gpio_configured_mask |= BIT64(gpio_num);
    }

    ESP_RETURN_ON_ERROR(gpio_set_level(gpio_num, level), TAG, "set GPIO %d failed", (int)gpio_num);
    return ESP_OK;
}

static void bsp_display_fill_data_gpio_nums(gpio_num_t data_gpio_nums[ESP_LCD_RGB_BUS_WIDTH_MAX])
{
    const gpio_num_t pins[ESP_LCD_RGB_BUS_WIDTH_MAX] = {
        BSP_LCD_DATA0,
        BSP_LCD_DATA1,
        BSP_LCD_DATA2,
        BSP_LCD_DATA3,
        BSP_LCD_DATA4,
        BSP_LCD_DATA5,
        BSP_LCD_DATA6,
        BSP_LCD_DATA7,
        BSP_LCD_DATA8,
        BSP_LCD_DATA9,
        BSP_LCD_DATA10,
        BSP_LCD_DATA11,
        BSP_LCD_DATA12,
        BSP_LCD_DATA13,
        BSP_LCD_DATA14,
        BSP_LCD_DATA15,
        GPIO_NUM_NC,
        GPIO_NUM_NC,
        GPIO_NUM_NC,
        GPIO_NUM_NC,
        GPIO_NUM_NC,
        GPIO_NUM_NC,
        GPIO_NUM_NC,
        GPIO_NUM_NC,
    };

    memcpy(data_gpio_nums, pins, sizeof(pins));
}

static void bsp_touch_get_rotation_flags(esp_lv_adapter_rotation_t rotation,
                                         bool *swap_xy,
                                         bool *mirror_x,
                                         bool *mirror_y)
{
    bool swap = false;
    bool x_mirror = false;
    bool y_mirror = false;

    switch (rotation) {
    case ESP_LV_ADAPTER_ROTATE_90:
        swap = true;
        x_mirror = true;
        break;
    case ESP_LV_ADAPTER_ROTATE_180:
        x_mirror = true;
        y_mirror = true;
        break;
    case ESP_LV_ADAPTER_ROTATE_270:
        swap = true;
        y_mirror = true;
        break;
    case ESP_LV_ADAPTER_ROTATE_0:
    default:
        break;
    }

    if (swap_xy) {
        *swap_xy = swap;
    }
    if (mirror_x) {
        *mirror_x = x_mirror;
    }
    if (mirror_y) {
        *mirror_y = y_mirror;
    }
}

static esp_err_t bsp_i2c_init(void)
{
    if (s_i2c_bus) {
        return ESP_OK;
    }

    const i2c_master_bus_config_t i2c_bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .sda_io_num = BSP_I2C_SDA,
        .scl_io_num = BSP_I2C_SCL,
        .i2c_port = I2C_NUM_0,
        .flags.enable_internal_pullup = true,
    };

    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_bus_config, &s_i2c_bus),
                        TAG, "create I2C bus failed");
    ESP_LOGI(TAG, "I2C bus initialized: SDA=%d, SCL=%d", BSP_I2C_SDA, BSP_I2C_SCL);
    return ESP_OK;
}

static i2s_std_config_t bsp_audio_default_i2s_config(void)
{
    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(BSP_AUDIO_DEFAULT_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(BSP_AUDIO_DEFAULT_BITS_PER_SAMPLE, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BSP_AUDIO_I2S_MCLK,
            .bclk = BSP_AUDIO_I2S_SCLK,
            .ws = BSP_AUDIO_I2S_LRCLK,
            .dout = BSP_AUDIO_I2S_SDOUT,
            .din = BSP_AUDIO_I2S_DSIN,
        },
    };

    return config;
}

/* ==========================================================================
 * Audio
 * ========================================================================== */

esp_err_t bsp_audio_init(const i2s_std_config_t *i2s_config)
{
    if (s_audio_data_if) {
        return ESP_OK;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_audio_tx_chan, &s_audio_rx_chan),
                        TAG, "create I2S channels failed");

    i2s_std_config_t default_config = bsp_audio_default_i2s_config();
    const i2s_std_config_t *active_config = i2s_config ? i2s_config : &default_config;

    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_audio_tx_chan, active_config),
                        TAG, "init I2S TX std mode failed");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_audio_rx_chan, active_config),
                        TAG, "init I2S RX std mode failed");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_audio_tx_chan), TAG, "enable I2S TX failed");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_audio_rx_chan), TAG, "enable I2S RX failed");

    audio_codec_i2s_cfg_t i2s_data_cfg = {
        .port = I2S_NUM_0,
        .tx_handle = s_audio_tx_chan,
        .rx_handle = s_audio_rx_chan,
    };
    s_audio_data_if = audio_codec_new_i2s_data(&i2s_data_cfg);
    ESP_RETURN_ON_FALSE(s_audio_data_if, ESP_FAIL, TAG, "create audio I2S data interface failed");

    ESP_LOGI(TAG, "Audio I2S initialized");
    return ESP_OK;
}

/* Bring-up of the shared-bus audio codec, see bsp_audio_codec_init() below. The
 * address of the probe must be the 7-bit one: i2c_master_probe() takes the raw
 * address without the read/write bit, while ES8389_CODEC_DEFAULT_ADDR is the 8-bit
 * form that the codec control interface shifts right on its own. */
#define BSP_AUDIO_CODEC_ADDR_7BIT        (ES8389_CODEC_DEFAULT_ADDR >> 1)  /* 0x10 */
#define BSP_AUDIO_CODEC_PROBE_TIMEOUT_MS (200)
/* Rate of the warm-up transfer below, the same 100 kHz the codec control interface
 * uses for its devices (the bus itself carries no rate, each device does). */
#define BSP_AUDIO_CODEC_RATE_HZ          (100 * 1000)
#define BSP_AUDIO_CODEC_SCL_WAIT_US      (30 * 1000)

/* The codec NACKs the first register write that reaches it while the I2S clocks are
 * only just running: the log of this board shows "Fail to write to dev 20" 13 ms
 * after bsp_audio_init() started the clocks, and nothing at all once the identical
 * sequence is repeated 166 ms later. es8389_open() ORs the outcome of every write it
 * makes into one value and then reports "Open fail", so that single NACK is enough
 * to take the whole audio path down. Let the codec settle first, then spend its first
 * data phase on the same write ourselves: a failure here costs one retry instead of
 * the audio service. */
#define BSP_AUDIO_CODEC_SETTLE_MS         (0)     /* 0: the audio path below is the vendor one */
#define BSP_AUDIO_CODEC_WARMUP_ATTEMPTS   (0)     /* 0: no warm-up write, exactly as the vendor build */
#define BSP_AUDIO_CODEC_WARMUP_RETRY_MS   (20)
#define BSP_AUDIO_CODEC_WARMUP_TIMEOUT_MS (100)
#define BSP_AUDIO_CODEC_FIRST_WRITE_REG   (0xF3)   /* isolation control: the first write of es8389_open() */
#define BSP_AUDIO_CODEC_FIRST_WRITE_VALUE (0x00)

static void bsp_audio_codec_warmup(void)
{
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BSP_AUDIO_CODEC_ADDR_7BIT,
        .scl_speed_hz = BSP_AUDIO_CODEC_RATE_HZ,
        .scl_wait_us = BSP_AUDIO_CODEC_SCL_WAIT_US,
    };
    i2c_master_dev_handle_t dev = NULL;
    esp_err_t ret = i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &dev);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "ES8389 warm-up: cannot add a device to the bus (%s)", esp_err_to_name(ret));
        return;
    }

    const uint8_t frame[2] = { BSP_AUDIO_CODEC_FIRST_WRITE_REG, BSP_AUDIO_CODEC_FIRST_WRITE_VALUE };
    for (int attempt = 1; attempt <= BSP_AUDIO_CODEC_WARMUP_ATTEMPTS; attempt++) {
        ret = i2c_master_transmit(dev, frame, sizeof(frame), BSP_AUDIO_CODEC_WARMUP_TIMEOUT_MS);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "ES8389 warm-up write 0x%02X=0x%02X acknowledged (attempt %d)",
                     frame[0], frame[1], attempt);
            break;
        }
        ESP_LOGW(TAG, "ES8389 warm-up write 0x%02X=0x%02X attempt %d/%d failed (%s)",
                 frame[0], frame[1], attempt, BSP_AUDIO_CODEC_WARMUP_ATTEMPTS, esp_err_to_name(ret));
        vTaskDelay(pdMS_TO_TICKS(BSP_AUDIO_CODEC_WARMUP_RETRY_MS));
    }

    i2c_master_bus_rm_device(dev);
}

static esp_codec_dev_handle_t bsp_audio_codec_init(esp_codec_dev_type_t dev_type,
                                                   esp_codec_dec_work_mode_t codec_mode,
                                                   int16_t pa_pin)
{
    esp_err_t ret = bsp_i2c_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C init failed (%s)", esp_err_to_name(ret));
        return NULL;
    }

    ret = bsp_audio_init(NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "audio init failed (%s)", esp_err_to_name(ret));
        return NULL;
    }

    /* Ask the codec whether it is on the bus before the driver opens it. This is
     * both a measurement and a cure: i2c_master_probe() runs that one transfer with
     * a 20 ms SCL timeout (a probe has no device configuration it could take
     * scl_wait_us from), so an answer here proves that the clock stretching of the
     * ES8389 lasts less than 20 ms - and therefore more than the 2500 us a device
     * that leaves scl_wait_us at its default is allowed, which is what makes the
     * first write of es8389_open() time out. The probe also wakes the codec up,
     * which keeps that same first write inside its own budget. */
    const esp_err_t probe_ret = i2c_master_probe(s_i2c_bus, BSP_AUDIO_CODEC_ADDR_7BIT,
                                                 BSP_AUDIO_CODEC_PROBE_TIMEOUT_MS);
    if (probe_ret == ESP_OK) {
        ESP_LOGI(TAG, "ES8389 answered at I2C 0x%02X before the codec bring-up",
                 BSP_AUDIO_CODEC_ADDR_7BIT);
    } else {
        ESP_LOGW(TAG, "the ES8389 did not answer at I2C 0x%02X (%s): it stretches SCL for longer than "
                      "the 20 ms a probe allows, the codec bring-up may fail",
                 BSP_AUDIO_CODEC_ADDR_7BIT, esp_err_to_name(probe_ret));
    }

    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(gpio_if, NULL, TAG, "create codec GPIO interface failed");

    /* Let the codec settle after the I2S clocks were just started, and spend the
     * first data phase of the bus on a write of our own (see the macros above). */
    vTaskDelay(pdMS_TO_TICKS(BSP_AUDIO_CODEC_SETTLE_MS));
    bsp_audio_codec_warmup();

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_0,
        .addr = ES8389_CODEC_DEFAULT_ADDR,
        .bus_handle = s_i2c_bus,
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    ESP_RETURN_ON_FALSE(ctrl_if, NULL, TAG, "create codec I2C control interface failed");

    esp_codec_dev_hw_gain_t gain = {
        .pa_voltage = 5.0f,
        .codec_dac_voltage = 3.3f,
    };

    es8389_codec_cfg_t es8389_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = codec_mode,
        .pa_pin = pa_pin,
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = false,
        .digital_mic = false,
        .invert_mclk = false,
        .invert_sclk = false,
        .hw_gain = gain,
        .no_dac_ref = false,
    };
    const audio_codec_if_t *codec_if = es8389_codec_new(&es8389_cfg);
    ESP_RETURN_ON_FALSE(codec_if, NULL, TAG, "create ES8389 codec interface failed");

    esp_codec_dev_cfg_t codec_dev_cfg = {
        .dev_type = dev_type,
        .codec_if = codec_if,
        .data_if = s_audio_data_if,
    };

    return esp_codec_dev_new(&codec_dev_cfg);
}

esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void)
{
    return bsp_audio_codec_init(ESP_CODEC_DEV_TYPE_OUT, ESP_CODEC_DEV_WORK_MODE_DAC, BSP_AUDIO_PA_CTRL);
}

esp_codec_dev_handle_t bsp_audio_codec_microphone_init(void)
{
    return bsp_audio_codec_init(ESP_CODEC_DEV_TYPE_IN, ESP_CODEC_DEV_WORK_MODE_ADC, GPIO_NUM_NC);
}

/* ==========================================================================
 * Button
 * ========================================================================== */

static uint16_t bsp_button_mv_midpoint(uint16_t a, uint16_t b)
{
    return (uint16_t)(((uint32_t)a + (uint32_t)b) / 2U);
}

static esp_err_t bsp_button_adc_init(void)
{
    if (s_button_adc_initialized) {
        return ESP_OK;
    }

    const adc_oneshot_unit_init_cfg_t unit_config = {
        .unit_id = ADC_UNIT_1,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit_config, &s_button_adc_handle),
                        TAG, "create button ADC unit failed");

    const adc_oneshot_chan_cfg_t channel_config = {
        .atten = ADC_ATTEN_DB_0,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_button_adc_handle, ADC_CHANNEL_0, &channel_config),
                        TAG, "configure button ADC channel failed");

    ESP_RETURN_ON_ERROR(bsp_s31_adc_calibration_init(s_button_adc_handle, ADC_UNIT_1, ADC_CHANNEL_0),
                        TAG, "button ADC software calibration failed");

    s_button_adc_initialized = true;
    ESP_LOGI(TAG, "Button ADC initialized on ADC1_CH0 with S31 software calibration");
    return ESP_OK;
}

static uint8_t bsp_button_get_key_level(button_driver_t *button_driver)
{
    bsp_adc_button_t *button = (bsp_adc_button_t *)button_driver;
    uint32_t raw_sum = 0;
    int raw = 0;

    for (int i = 0; i < BSP_BUTTON_ADC_SAMPLE_COUNT; i++) {
        if (adc_oneshot_read(s_button_adc_handle, ADC_CHANNEL_0, &raw) != ESP_OK) {
            return BUTTON_INACTIVE;
        }
        raw_sum += raw;
    }
    raw = raw_sum / BSP_BUTTON_ADC_SAMPLE_COUNT;

    int voltage_mv = 0;
    if (bsp_s31_adc_calibration_raw_to_mv(ADC_UNIT_1, raw, &voltage_mv) != ESP_OK) {
        return BUTTON_INACTIVE;
    }
    return (voltage_mv >= button->min_mv && voltage_mv <= button->max_mv) ? BUTTON_ACTIVE : BUTTON_INACTIVE;
}

esp_err_t bsp_iot_button_create(button_handle_t btn_array[], int *btn_cnt, int btn_array_size)
{
    ESP_RETURN_ON_FALSE(btn_array && btn_array_size >= BSP_BUTTON_NUM,
                        ESP_ERR_INVALID_ARG, TAG, "invalid button output array");

    ESP_RETURN_ON_ERROR(bsp_button_adc_init(), TAG, "button ADC init failed");

    const button_config_t button_config = {0};

    esp_err_t ret = ESP_OK;
    for (int i = 0; i < BSP_BUTTON_NUM; i++) {
        s_button_driver[i].base.get_key_level = bsp_button_get_key_level;
        s_button_driver[i].index = i;

        if (i == 0) {
            uint16_t upper = bsp_button_mv_midpoint(s_button_voltage_center_mv[i], s_button_voltage_center_mv[i + 1]);
            uint16_t margin = upper - s_button_voltage_center_mv[i];
            s_button_driver[i].min_mv = s_button_voltage_center_mv[i] > margin ?
                                        s_button_voltage_center_mv[i] - margin : 0;
            s_button_driver[i].max_mv = upper;
        } else if (i == BSP_BUTTON_NUM - 1) {
            uint16_t lower = bsp_button_mv_midpoint(s_button_voltage_center_mv[i - 1], s_button_voltage_center_mv[i]);
            s_button_driver[i].min_mv = lower;
            s_button_driver[i].max_mv = bsp_button_mv_midpoint(s_button_voltage_center_mv[i], s_button_idle_voltage_mv);
        } else {
            s_button_driver[i].min_mv = bsp_button_mv_midpoint(s_button_voltage_center_mv[i - 1],
                                                               s_button_voltage_center_mv[i]);
            s_button_driver[i].max_mv = bsp_button_mv_midpoint(s_button_voltage_center_mv[i],
                                                               s_button_voltage_center_mv[i + 1]);
        }

        ESP_LOGI(TAG, "Button %d threshold: center=%u mV, range=%u-%u mV",
                 i,
                 s_button_voltage_center_mv[i],
                 s_button_driver[i].min_mv,
                 s_button_driver[i].max_mv);
        ret |= iot_button_create(&button_config, &s_button_driver[i].base, &btn_array[i]);
    }

    if (btn_cnt) {
        *btn_cnt = BSP_BUTTON_NUM;
    }
    return ret;
}

/* ==========================================================================
 * LED
 * ========================================================================== */

esp_err_t bsp_led_init(void)
{
    if (s_led_strip) {
        return ESP_OK;
    }

    const led_strip_config_t strip_config = {
        .strip_gpio_num = BSP_LED_WS2812,
        .max_leds = BSP_LED_NUM,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags = {
            .invert_out = false,
        },
    };
    const led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = 0,
        .flags = {
            .with_dma = false,
        },
    };

    ESP_RETURN_ON_ERROR(led_strip_new_rmt_device(&strip_config, &rmt_config, &s_led_strip),
                        TAG, "create WS2812 LED strip failed");
    ESP_RETURN_ON_ERROR(led_strip_clear(s_led_strip), TAG, "clear WS2812 LED failed");
    ESP_LOGI(TAG, "WS2812 LED initialized on GPIO%d", BSP_LED_WS2812);
    return ESP_OK;
}

esp_err_t bsp_led_set_rgb(bsp_led_t led, uint8_t red, uint8_t green, uint8_t blue)
{
    ESP_RETURN_ON_FALSE(led < BSP_LED_NUM, ESP_ERR_INVALID_ARG, TAG, "invalid LED index");
    ESP_RETURN_ON_ERROR(bsp_led_init(), TAG, "LED init failed");
    ESP_RETURN_ON_ERROR(led_strip_set_pixel(s_led_strip, led, red, green, blue),
                        TAG, "set LED pixel failed");
    return led_strip_refresh(s_led_strip);
}

esp_err_t bsp_led_clear(void)
{
    ESP_RETURN_ON_ERROR(bsp_led_init(), TAG, "LED init failed");
    return led_strip_clear(s_led_strip);
}

/* ==========================================================================
 * Touch
 * ==========================================================================
 *
 * The module carries a Goodix GT911 and is brought up the way the reference
 * driver of this panel does it (正点原子 gt9xxx.c - see the local component
 * esp_lcd_touch_gt911), but the reset and the address strap are handed over to
 * that driver (rst_gpio_num / int_gpio_num of its bus configuration):
 *
 *   - the I2C address is latched from the level of INT while RST is released
 *     (INT high -> 0x14, INT low -> 0x5D), so the driver pulses RST with INT
 *     held at the strap level and then probes both addresses: whichever answers
 *     is the address it uses - and it logs both probes, so the strap of a module
 *     is read off the log instead of being assumed;
 *   - a floating INT gives a random address (the reference measures 2 misses out
 *     of 3 power-ups), so the candidates below are tried in turn: INT high first
 *     (0x14, the strap of the reference driver of this module, and the level the
 *     line has to carry in normal operation, because a GT911 that resets itself
 *     re-latches its address from it), then INT low (0x5D);
 *   - after the reset the controller needs >= 100 ms before it answers on I2C
 *     (it loads its panel configuration from flash in that window);
 *   - a transfer timeout is the shared bus being busy (the camera SCCB and the
 *     audio codec sit on it), not the controller refusing an address: those
 *     attempts are repeated, anything else moves on to the next candidate.
 *
 * The driver keeps both pins afterwards, which is what lets it bring the
 * controller back when it stops answering (see recover_after_failures). The LVGL
 * adapter keeps polling the controller: config.rst_gpio_num / int_gpio_num stay
 * GPIO_NUM_NC, so the base component neither resets the controller nor waits for
 * an INT edge that a floating pad may never provide.
 */

#define BSP_TOUCH_GT_ADDR_ALT          (0x14)        /* latched while INT is high */
#define BSP_TOUCH_GT_ADDR              (0x5D)        /* latched while INT is low */
#define BSP_TOUCH_GT_STRAP_HIGH_LEVEL  (1)
#define BSP_TOUCH_GT_STRAP_LOW_LEVEL   (0)
#define BSP_TOUCH_I2C_SCL_HZ           (100 * 1000)  /* 400 kHz is not reliable on this shared bus */
#define BSP_TOUCH_I2C_SCL_WAIT_US      (30000)       /* the controller holds SCL longer than the IDF default of 2500 us */
/* One transfer waits for the shared bus for this long, and the bus is also the
 * one the camera SCCB and the codec use: 100 ms was short enough for the bus lock
 * to expire while the camera was reading a frame. The controller was answering
 * fine in that situation, so the driver saw a timeout that had nothing to do with
 * it - and, worse, a failure that looked like a wedge. */
#define BSP_TOUCH_I2C_XFER_TIMEOUT_MS  (1000)
#define BSP_TOUCH_RESET_RELEASE_MS     (500)         /* 2026-11-24: 200 -> 500 ms（与驱动默认一致；复位释放到首次通信的等待） */
#define BSP_TOUCH_BRINGUP_ATTEMPTS     (3)           /* the reference retries the cold reset 3 times */
#define BSP_TOUCH_BRINGUP_RETRY_MS     (100)         /* back-off before the same strap is tried again */
#define BSP_TOUCH_RECOVER_AFTER_FAILURES (8)         /* failed transfers in a row that make the driver reset the controller
                                                      * 2026-11-25: 5 -> 8。恢复一次要冷复位+重新探活，
                                                      * 实测阻塞 LVGL 任务 >1 s。现场报错多为共享总线的
                                                      * 瞬时争用（ES8389 / 摄像头 SCCB），并非控制器死掉，
                                                      * 提高门槛可显著减少"为了两次抢总线而整机复位"的次数。
                                                      * 真的死了也只是晚 3 次读（退避期间合计约 3 s）才复位。 */
#define BSP_TOUCH_IDLE_POLL_INTERVAL_MS  (100)       /* poll rate of the driver while nothing is touched
                                                      * 2026-11-25: 50 -> 100 ms。仅在拿不到 INT 时生效
                                                      * （INT 可用时门控决定读不读），这里只是兜底节流。 */

/* [2026-11-26] LVGL 这一路 touch indev 的读取周期，默认是 LV_DEF_REFR_PERIOD = 15 ms。
 *
 * 为什么单独降频而不是改驱动：
 *   驱动层"跳过读"会破坏 GT911 的报告消费协议（必须读 header + 读点块 + 写清零，
 *   控制器才产生下一条），跳过 → 旧报告被重复 publish → **点一下变双击**（实测）。
 *   所以改成"问得少一点"：每次仍是完整一次读取，事务数线性下降、协议不破坏。
 *
 * 数值权衡：
 *   15 ms → 66.7 次/秒 × 3 事务 ≈ 200 事务/秒（移动时）
 *   30 ms → 33.3 次/秒 × 3 事务 ≈ 100 事务/秒（−50%）
 *   40 ms → 25   次/秒 × 3 事务 ≈  75 事务/秒（−62%）
 *   取 30 ms：点击判定（按下/抬起各需一次报告）完全够用，且给长按判定留了 30 ms 粒度。
 *   再往上调会开始影响"快速连点"的识别。
 *
 * 只能改这一路 indev 的 timer：LV_DEF_REFR_PERIOD 同时是 UI 渲染的基础周期，
 * 改它会连带影响画面刷新节奏。 */
#ifndef BSP_TOUCH_INDEV_PERIOD_MS
#define BSP_TOUCH_INDEV_PERIOD_MS        (30)
#endif

/* Diagnostic probes of the shared bus, used when the controller does not come up
 * (see bsp_touch_diag_report()). The camera address is OV3660_SCCB_ADDR of
 * esp_cam_sensor, repeated here because this component does not depend on it. */
#define BSP_TOUCH_DIAG_CAMERA_ADDR     (0x3C)        /* OV3660 SCCB */
#define BSP_TOUCH_DIAG_PROBE_TIMEOUT_MS (100)

/* What a failed bring-up cannot tell apart from the logs of the driver: the
 * controller is not on the board at all, it is there but does not answer its
 * registers, or the bus is held by one of the other devices. This reports the
 * levels of the touch pads and asks every known device of the bus - the addresses
 * the GT911 can latch (0x14/0x5D), the audio codec (0x10) and the camera (0x3C) -
 * whether it answers. Every address below is the 7-bit form i2c_master_probe()
 * expects: the codec is given as the 8-bit ES8389_CODEC_DEFAULT_ADDR in the table
 * for readability and shifted right where the table is walked. */
static void bsp_touch_diag_report(void)
{
    static const struct {
        uint8_t addr;
        const char *what;
    } devices[] = {
        { BSP_TOUCH_GT_ADDR_ALT, "GT911, INT high strap" },
        { BSP_TOUCH_GT_ADDR, "GT911, INT low strap" },
        { ES8389_CODEC_DEFAULT_ADDR >> 1, "ES8389 audio codec" },   /* the probe wants 7-bit */
        { BSP_TOUCH_DIAG_CAMERA_ADDR, "OV3660 camera SCCB" },
    };

    ESP_LOGE(TAG, "touch bring-up diagnostics: SDA GPIO%d level %d, SCL GPIO%d level %d, "
                  "RST GPIO%d level %d, INT GPIO%d level %d",
             BSP_I2C_SDA, gpio_get_level(BSP_I2C_SDA), BSP_I2C_SCL, gpio_get_level(BSP_I2C_SCL),
             BSP_LCD_TOUCH_RST, gpio_get_level(BSP_LCD_TOUCH_RST),
             BSP_LCD_TOUCH_INT, gpio_get_level(BSP_LCD_TOUCH_INT));

    for (size_t i = 0; i < sizeof(devices) / sizeof(devices[0]); i++) {
        const esp_err_t ret = i2c_master_probe(s_i2c_bus, devices[i].addr, BSP_TOUCH_DIAG_PROBE_TIMEOUT_MS);
        ESP_LOGE(TAG, "  I2C 0x%02X (%s): %s", devices[i].addr, devices[i].what,
                 (ret == ESP_OK) ? "answered" : esp_err_to_name(ret));
    }
}

/* --- Which touch controller sits in the socket? ----------------------------
 *
 * 0x8140 of both panels holds a four byte product id: the GT911 module reports
 * "911", the GT1151Q that this board ships with reports "1158". The I2C address
 * depends on the level INT carries while RST is released (INT low -> 0x5D,
 * INT high -> 0x14), so both addresses are probed. Read only - no reset and no
 * table write - so it cannot disturb whichever module is in the socket.
 * ------------------------------------------------------------------------- */
#define BSP_TOUCH_GT_PRODUCT_ID_REG (0x8140)

static bool bsp_touch_is_gt911(void)
{
    static const uint8_t addrs[] = { BSP_TOUCH_GT_ADDR, BSP_TOUCH_GT_ADDR_ALT };
    const uint8_t reg[2] = { (uint8_t)(BSP_TOUCH_GT_PRODUCT_ID_REG >> 8),
                             (uint8_t)(BSP_TOUCH_GT_PRODUCT_ID_REG & 0xFF) };

    for (size_t i = 0; i < sizeof(addrs) / sizeof(addrs[0]); i++) {
        const i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addrs[i],
            .scl_speed_hz = BSP_TOUCH_I2C_SCL_HZ,
            .scl_wait_us = BSP_TOUCH_I2C_SCL_WAIT_US,
        };
        i2c_master_dev_handle_t dev = NULL;
        uint8_t id[4] = { 0 };

        if (i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &dev) != ESP_OK) {
            continue;
        }
        const esp_err_t ret = i2c_master_transmit_receive(dev, reg, sizeof(reg), id, sizeof(id),
                                                          BSP_TOUCH_I2C_XFER_TIMEOUT_MS);
        (void)i2c_master_bus_rm_device(dev);

        if (ret != ESP_OK) {
            ESP_LOGD(TAG, "touch identify: I2C 0x%02X did not answer (%s)", addrs[i], esp_err_to_name(ret));
            continue;
        }

        ESP_LOGI(TAG, "touch controller at I2C 0x%02X identifies as %c%c%c%c", addrs[i],
                 (char)id[0], (char)id[1], (char)id[2], (char)id[3]);
        return memcmp(id, "911", 3) == 0;
    }

    ESP_LOGW(TAG, "no touch controller answered on I2C 0x%02X or 0x%02X, using the GT1151 driver "
                  "(the panel this board ships with)", addrs[0], addrs[1]);
    return false;
}

/* The GT1151Q panel of the board, driven by the stock driver of that panel family.
 * It creates its own I2C device inside esp_lcd_new_panel_io_i2c(), so the panel IO
 * handle has to stay alive for as long as the touch handle does. */
static esp_err_t bsp_touch_new_gt1151(const esp_lcd_touch_config_t *touch_config,
                                      esp_lcd_touch_handle_t *ret_touch)
{
    esp_lcd_panel_io_i2c_config_t touch_io_config = ESP_LCD_TOUCH_IO_I2C_GT1151_CONFIG();
    touch_io_config.scl_speed_hz = BSP_TOUCH_I2C_SCL_HZ;

    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_i2c_bus, &touch_io_config, &s_touch_io),
                        TAG, "create GT1151 panel IO failed");
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_gt1151(s_touch_io, touch_config, &s_touch),
                        TAG, "create GT1151 touch failed");

    *ret_touch = s_touch;
    ESP_LOGI(TAG, "GT1151 touch initialized (I2C 0x%02X, %d kHz SCL)", BSP_TOUCH_GT_ADDR_ALT,
             BSP_TOUCH_I2C_SCL_HZ / 1000);
    return ESP_OK;
}

esp_err_t bsp_touch_new(esp_lv_adapter_rotation_t rotation, esp_lcd_touch_handle_t *ret_touch)
{
    ESP_RETURN_ON_FALSE(ret_touch, ESP_ERR_INVALID_ARG, TAG, "touch handle output is null");

    if (s_touch) {
        *ret_touch = s_touch;
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "I2C init failed");

    bool swap_xy = false;
    bool mirror_x = false;
    bool mirror_y = false;
    bsp_touch_get_rotation_flags(rotation, &swap_xy, &mirror_x, &mirror_y);

    const esp_lcd_touch_config_t touch_config = {
        .x_max = BSP_LCD_H_RES,
        .y_max = BSP_LCD_V_RES,
        /* The BSP polls the controller and hands RST/INT to the driver through the
         * bus configuration of esp_lcd_touch_new_i2c_gt911() below, so the base
         * component must not touch either pin: it would reset the controller itself
         * and wait for an INT edge that a floating pad may never provide. */
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
    };

    /* Both panels of this board are GT9xxx parts and answer at 0x8140 with a four byte
     * product id: the GT911 module reports "911", the GT1151Q of the board reports
     * "1158". The address they answer on depends on the level INT carries while RST
     * is released (INT low -> 0x5D, INT high -> 0x14), so both are probed. This runs
     * before either driver touches RST/INT, i.e. on the address the controller
     * latched when its module was powered - the address it still answers on.
     * Read only: no reset, no table write, safe for either module. */
    if (!bsp_touch_is_gt911()) {
        return bsp_touch_new_gt1151(&touch_config, ret_touch);
    }

    /* Address candidates and the INT level that latches each of them, in the order
     * they are tried.
     *
     * INT LOW (0x5D) comes first: the official project of this panel family
     * ("1-电容触摸屏野火—触摸画板", I2C_ResetChip()) drives INT low while it releases
     * RST so that the controller straps to 0xBA/0xBB, i.e. 0x5D, and with that strap
     * the touch engine of this module scans. The previous order tried INT high
     * (0x14) first; the controller answered there but its engine never reported a
     * point while a finger was held on the glass (see the table trial of the touch
     * driver). 0x14 stays as the second candidate. The driver probes both addresses
     * after every reset, so a candidate decides the level INT is driven to while RST
     * is released. */
    const struct {
        uint8_t addr;
        uint8_t strap_level;
    } candidates[] = {
        { BSP_TOUCH_GT_ADDR, BSP_TOUCH_GT_STRAP_LOW_LEVEL },
        { BSP_TOUCH_GT_ADDR_ALT, BSP_TOUCH_GT_STRAP_HIGH_LEVEL },
    };

    esp_err_t ret = ESP_ERR_NOT_FOUND;
    uint8_t dev_addr = candidates[0].addr;

    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]) && !s_touch; i++) {
        for (int attempt = 1; attempt <= BSP_TOUCH_BRINGUP_ATTEMPTS && !s_touch; attempt++) {
            const esp_lcd_touch_gt911_bus_config_t bus_config = {
                .dev_addr = candidates[i].addr,
                .scl_speed_hz = BSP_TOUCH_I2C_SCL_HZ,
                .scl_wait_us = BSP_TOUCH_I2C_SCL_WAIT_US,
                .transaction_timeout_ms = BSP_TOUCH_I2C_XFER_TIMEOUT_MS,
                /* RST and INT: the driver resets the controller with INT held at
                 * the strap level, probes both addresses and keeps both pins for
                 * the recovery it runs when the controller stops answering. */
                .rst_gpio_num = BSP_LCD_TOUCH_RST,
                .int_gpio_num = BSP_LCD_TOUCH_INT,
                .strap_level = candidates[i].strap_level,
                .alt_dev_addr = candidates[1 - i].addr,
                .recover_after_failures = BSP_TOUCH_RECOVER_AFTER_FAILURES,
                .idle_poll_interval_ms = BSP_TOUCH_IDLE_POLL_INTERVAL_MS,
                .reset_release_ms = BSP_TOUCH_RESET_RELEASE_MS,
                .sda_gpio_num = BSP_I2C_SDA,
                .scl_gpio_num = BSP_I2C_SCL,
            };

            ret = esp_lcd_touch_new_i2c_gt911(s_i2c_bus, &bus_config, &touch_config, &s_touch);
            if (ret == ESP_OK) {
                break;
            }

            s_touch = NULL;
            ESP_LOGW(TAG, "GT911 bring-up %d/%d with INT level %u (I2C 0x%02X) failed (%s)%s",
                     attempt, BSP_TOUCH_BRINGUP_ATTEMPTS, (unsigned)candidates[i].strap_level,
                     candidates[i].addr, esp_err_to_name(ret),
                     (ret == ESP_ERR_TIMEOUT) ? ": the shared bus was busy, the controller is not at fault" : "");

            /* ESP_ERR_TIMEOUT is the bus lock expiring, so another device occupied
             * the bus: the same strap is tried again. Anything else is the
             * controller refusing the address, so the other strap is next. */
            if (ret != ESP_ERR_TIMEOUT) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(BSP_TOUCH_BRINGUP_RETRY_MS));
        }
    }

    if (ret != ESP_OK) {
        /* Nothing came up: report what the shared bus looks like before giving up
         * (a bus held by another device, a controller that is not there, an
         * address that answers but does not identify as a GT9xxx). */
        bsp_touch_diag_report();
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "the GT911 did not answer on I2C 0x%02X or 0x%02X",
                        BSP_TOUCH_GT_ADDR_ALT, BSP_TOUCH_GT_ADDR);

    /* Report the address the controller really latched: the driver probes both of
     * them after its reset and can have picked the other one of the pair above. */
    if (esp_lcd_touch_gt911_get_address(s_touch, &dev_addr) != ESP_OK) {
        dev_addr = candidates[0].addr;
    }

    /* Keep the coordinate range the controller reports in its own panel config:
     * bsp_touch_get_adapter_scale() maps it onto the display. */
    if (esp_lcd_touch_gt911_get_geometry(s_touch, &s_touch_range_x, &s_touch_range_y) != ESP_OK) {
        s_touch_range_x = 0;
        s_touch_range_y = 0;
    }
    s_touch_range_valid = (s_touch_range_x > 0 && s_touch_range_y > 0);

    *ret_touch = s_touch;
    /* The read path is INT-gated (see esp_lcd_touch_gt911.c): a low INT means "no
     * report pending" and the driver then does not touch the I2C bus at all, with a
     * 500 ms watchdog forcing one real read. Log the level seen at bring-up so the
     * polarity can be checked at a glance. */
    ESP_LOGI(TAG, "GT911 touch initialized (I2C 0x%02X, %d kHz SCL, output range %ux%u, "
                  "INT-gated reads on GPIO%d (level now %d), reset+probe recovery after %d failures)",
             dev_addr, BSP_TOUCH_I2C_SCL_HZ / 1000, s_touch_range_x, s_touch_range_y,
             (int)BSP_LCD_TOUCH_INT, gpio_get_level(BSP_LCD_TOUCH_INT),
             BSP_TOUCH_RECOVER_AFTER_FAILURES);
    return ESP_OK;
}

esp_err_t bsp_touch_int_stats(bsp_touch_int_stats_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_touch == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t ret = esp_lcd_touch_gt911_get_int_gate_stats(
        s_touch, &out->skipped, &out->reads, &out->forced, &out->int_level);
    return ret;
}

/* Map the coordinate range the controller reports onto the RGB panel. A GT911 is
 * programmed for the glass it is bonded to, so the range can differ from the
 * 800x480 of this module; without a scale factor such a panel would only react in
 * part of the screen. The driver mirrors with that range and the base component
 * swaps the axes for rotated orientations, so the factors below follow the axes
 * as they arrive at LVGL. */
static void bsp_touch_get_adapter_scale(esp_lv_adapter_rotation_t rotation,
                                        float *ret_scale_x,
                                        float *ret_scale_y)
{
    float scale_x = 1.0f;
    float scale_y = 1.0f;

    if (s_touch_range_valid) {
        bool swap_xy = false;
        bool mirror_x = false;
        bool mirror_y = false;
        bsp_touch_get_rotation_flags(rotation, &swap_xy, &mirror_x, &mirror_y);

        const float src_x = swap_xy ? (float)s_touch_range_y : (float)s_touch_range_x;
        const float src_y = swap_xy ? (float)s_touch_range_x : (float)s_touch_range_y;
        const float dst_x = swap_xy ? (float)BSP_LCD_V_RES : (float)BSP_LCD_H_RES;
        const float dst_y = swap_xy ? (float)BSP_LCD_H_RES : (float)BSP_LCD_V_RES;

        if (src_x > 0.0f && src_y > 0.0f) {
            scale_x = dst_x / src_x;
            scale_y = dst_y / src_y;
        }

        if (scale_x != 1.0f || scale_y != 1.0f) {
            ESP_LOGI(TAG, "GT911 coordinate scale x=%.4f y=%.4f (touch %ux%u -> display %ux%u, rotation %d)",
                     scale_x, scale_y, s_touch_range_x, s_touch_range_y,
                     BSP_LCD_H_RES, BSP_LCD_V_RES, (int)rotation);
        }
    }

    if (ret_scale_x) {
        *ret_scale_x = scale_x;
    }
    if (ret_scale_y) {
        *ret_scale_y = scale_y;
    }
}

/* ==========================================================================
 * Camera
 * ========================================================================== */

static bsp_camera_config_t bsp_camera_get_default_config(void)
{
    const bsp_camera_config_t config = BSP_CAMERA_DEFAULT_CONFIG();
    return config;
}

static esp_err_t bsp_camera_video_ioctl(int fd, unsigned long request, void *arg, const char *name)
{
    int ret = ioctl(fd, request, arg);
    ESP_RETURN_ON_FALSE(ret == 0, ESP_FAIL, TAG, "esp-video %s failed", name);
    return ESP_OK;
}

static uint32_t bsp_camera_to_v4l2_pixel_format(bsp_camera_pixel_format_t pixel_format)
{
    switch (pixel_format) {
    case BSP_CAMERA_PIXEL_FORMAT_RGB565_BE:
        return V4L2_PIX_FMT_RGB565X;
    case BSP_CAMERA_PIXEL_FORMAT_RGB565:
        return V4L2_PIX_FMT_RGB565;
    case BSP_CAMERA_PIXEL_FORMAT_JPEG:
    default:
        return V4L2_PIX_FMT_JPEG;
    }
}

static void bsp_camera_fill_dvp_pins(esp_cam_ctlr_dvp_pin_config_t *pin_cfg)
{
    *pin_cfg = (esp_cam_ctlr_dvp_pin_config_t) {
        .data_width = 8,
        .data_io = {
            BSP_CAMERA_D0,
            BSP_CAMERA_D1,
            BSP_CAMERA_D2,
            BSP_CAMERA_D3,
            BSP_CAMERA_D4,
            BSP_CAMERA_D5,
            BSP_CAMERA_D6,
            BSP_CAMERA_D7,
        },
        .vsync_io = BSP_CAMERA_VSYNC,
        .de_io = BSP_CAMERA_HSYNC,
        .pclk_io = BSP_CAMERA_PCLK,
        .xclk_io = BSP_CAMERA_XCLK,
    };
}

static esp_err_t bsp_camera_video_init(bsp_camera_t *camera)
{
    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "camera shared I2C init failed");

    esp_cam_ctlr_dvp_pin_config_t dvp_pin = {0};
    bsp_camera_fill_dvp_pins(&dvp_pin);

    esp_video_init_dvp_config_t dvp_config = {
        .sccb_config = {
            .init_sccb = false,
            .i2c_handle = s_i2c_bus,
            .freq = BSP_CAMERA_DEFAULT_SCCB_FREQ_HZ,
        },
        .reset_pin = BSP_CAMERA_RESET,
        .pwdn_pin = BSP_CAMERA_PWDN,
        .dvp_pin = dvp_pin,
        .xclk_freq = camera->config.xclk_freq_hz,
    };
    esp_video_init_config_t video_config = {
        .dvp = &dvp_config,
    };

    ESP_LOGI(TAG, "Initializing camera: dev=%s, shared_i2c=1, xclk=%"PRIu32,
             ESP_VIDEO_DVP_DEVICE_NAME, camera->config.xclk_freq_hz);
    ESP_RETURN_ON_ERROR(esp_video_init_with_flags(&video_config, ESP_VIDEO_INIT_FLAGS_DVP),
                        TAG, "esp-video DVP init failed");
    camera->video_initialized = true;

    camera->video_fd = open(ESP_VIDEO_DVP_DEVICE_NAME, O_RDWR);
    ESP_RETURN_ON_FALSE(camera->video_fd >= 0, ESP_FAIL, TAG, "open %s failed", ESP_VIDEO_DVP_DEVICE_NAME);

    struct v4l2_format format = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .fmt.pix = {
            .width = camera->config.width,
            .height = camera->config.height,
            .pixelformat = bsp_camera_to_v4l2_pixel_format(camera->config.pixel_format),
        },
    };
    ESP_RETURN_ON_ERROR(bsp_camera_video_ioctl(camera->video_fd, VIDIOC_S_FMT, &format, "S_FMT"),
                        TAG, "esp-video set format failed");

    camera->format.width = format.fmt.pix.width;
    camera->format.height = format.fmt.pix.height;
    camera->format.pixelformat = format.fmt.pix.pixelformat;
    camera->format.bytesperline = format.fmt.pix.bytesperline;
    camera->format.sizeimage = format.fmt.pix.sizeimage;
    camera->frame_size = format.fmt.pix.sizeimage;
    ESP_LOGI(TAG, "Camera format: %"PRIu32"x%"PRIu32", fourcc=%c%c%c%c, stride=%"PRIu32", size=%"PRIu32,
             camera->format.width,
             camera->format.height,
             (char)(camera->format.pixelformat & 0xff),
             (char)((camera->format.pixelformat >> 8) & 0xff),
             (char)((camera->format.pixelformat >> 16) & 0xff),
             (char)((camera->format.pixelformat >> 24) & 0xff),
             camera->format.bytesperline,
             camera->format.sizeimage);

    struct v4l2_requestbuffers req = {
        .count = BSP_CAMERA_BUFFER_COUNT,
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
    };
    ESP_RETURN_ON_ERROR(bsp_camera_video_ioctl(camera->video_fd, VIDIOC_REQBUFS, &req, "REQBUFS"),
                        TAG, "esp-video request buffers failed");
    ESP_RETURN_ON_FALSE(req.count > 0 && req.count <= BSP_CAMERA_BUFFER_COUNT,
                        ESP_FAIL, TAG, "unexpected esp-video buffer count: %"PRIu32, req.count);

    for (uint32_t i = 0; i < req.count; i++) {
        struct v4l2_buffer buf = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .memory = V4L2_MEMORY_MMAP,
            .index = i,
        };
        ESP_RETURN_ON_ERROR(bsp_camera_video_ioctl(camera->video_fd, VIDIOC_QUERYBUF, &buf, "QUERYBUF"),
                            TAG, "esp-video query buffer failed");
        void *mapped_buffer = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                                   camera->video_fd, buf.m.offset);
        ESP_RETURN_ON_FALSE(mapped_buffer && mapped_buffer != MAP_FAILED,
                            ESP_FAIL, TAG, "esp-video mmap buffer %"PRIu32" failed", i);
        camera->video_buffer[i] = mapped_buffer;
        camera->video_buffer_length[i] = buf.length;
        ESP_RETURN_ON_ERROR(bsp_camera_video_ioctl(camera->video_fd, VIDIOC_QBUF, &buf, "QBUF"),
                            TAG, "esp-video queue buffer failed");
        ESP_LOGI(TAG, "Camera buffer[%"PRIu32"]: ptr=%p, length=%"PRIu32,
                 i, camera->video_buffer[i], buf.length);
    }

    return ESP_OK;
}

esp_err_t bsp_camera_open(const bsp_camera_config_t *config, bsp_camera_t **ret_camera)
{
    ESP_RETURN_ON_FALSE(ret_camera, ESP_ERR_INVALID_ARG, TAG, "camera handle output is null");
    *ret_camera = NULL;

    bsp_camera_config_t active_config = config ? *config : bsp_camera_get_default_config();
    if (active_config.width == 0) {
        active_config.width = BSP_CAMERA_DEFAULT_WIDTH;
    }
    if (active_config.height == 0) {
        active_config.height = BSP_CAMERA_DEFAULT_HEIGHT;
    }
    if (active_config.xclk_freq_hz == 0) {
        active_config.xclk_freq_hz = BSP_CAMERA_DEFAULT_XCLK_FREQ_HZ;
    }

    bsp_camera_t *camera = heap_caps_calloc(1, sizeof(*camera), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_NO_MEM, TAG, "no memory for camera context");
    camera->config = active_config;
    camera->video_fd = -1;

    esp_err_t ret = bsp_camera_video_init(camera);
    ESP_GOTO_ON_ERROR(ret, error, TAG, "esp-video camera init failed");

    *ret_camera = camera;
    return ESP_OK;

error:
    bsp_camera_close(camera);
    return ret;
}

esp_err_t bsp_camera_start(bsp_camera_t *camera)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "camera handle is null");
    if (camera->started) {
        return ESP_OK;
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ESP_RETURN_ON_ERROR(bsp_camera_video_ioctl(camera->video_fd, VIDIOC_STREAMON, &type, "STREAMON"),
                        TAG, "esp-video stream on failed");
    camera->started = true;
    ESP_LOGI(TAG, "Camera stream started");
    return ESP_OK;
}

esp_err_t bsp_camera_set_jpeg_quality(bsp_camera_t *camera, int quality)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "camera handle is null");
    (void)quality;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_camera_set_orientation(bsp_camera_t *camera, bool horizontal_mirror, bool vertical_flip)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "camera handle is null");
    (void)horizontal_mirror;
    (void)vertical_flip;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_camera_stop(bsp_camera_t *camera)
{
    ESP_RETURN_ON_FALSE(camera, ESP_ERR_INVALID_ARG, TAG, "camera handle is null");
    if (!camera->started) {
        return ESP_OK;
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ESP_RETURN_ON_ERROR(bsp_camera_video_ioctl(camera->video_fd, VIDIOC_STREAMOFF, &type, "STREAMOFF"),
                        TAG, "esp-video stream off failed");
    camera->started = false;
    ESP_LOGI(TAG, "Camera stream stopped");
    return ESP_OK;
}

esp_err_t bsp_camera_get_frame(bsp_camera_t *camera, bsp_camera_frame_t *frame)
{
    ESP_RETURN_ON_FALSE(camera && frame, ESP_ERR_INVALID_ARG, TAG, "invalid get frame argument");
    ESP_RETURN_ON_FALSE(camera->started, ESP_ERR_INVALID_STATE, TAG, "camera stream is not started");

    memset(&camera->dqbuf, 0, sizeof(camera->dqbuf));
    camera->dqbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    camera->dqbuf.memory = V4L2_MEMORY_MMAP;
    ESP_RETURN_ON_ERROR(bsp_camera_video_ioctl(camera->video_fd, VIDIOC_DQBUF, &camera->dqbuf, "DQBUF"),
                        TAG, "esp-video dequeue buffer failed");
    ESP_RETURN_ON_FALSE(camera->dqbuf.index < BSP_CAMERA_BUFFER_COUNT &&
                        camera->video_buffer[camera->dqbuf.index],
                        ESP_FAIL, TAG, "esp-video invalid dequeued buffer index: %"PRIu32, camera->dqbuf.index);

    if (!camera->first_frame_logged) {
        ESP_LOGI(TAG, "Camera first frame: index=%"PRIu32", bytes=%"PRIu32", length=%"PRIu32,
                 camera->dqbuf.index, camera->dqbuf.bytesused, camera->dqbuf.length);
        camera->first_frame_logged = true;
    }

    frame->data = camera->video_buffer[camera->dqbuf.index];
    frame->size = camera->dqbuf.bytesused ? camera->dqbuf.bytesused : camera->frame_size;
    frame->index = camera->dqbuf.index;
    return ESP_OK;
}

esp_err_t bsp_camera_return_frame(bsp_camera_t *camera, const bsp_camera_frame_t *frame)
{
    ESP_RETURN_ON_FALSE(camera && frame, ESP_ERR_INVALID_ARG, TAG, "invalid return frame argument");
    ESP_RETURN_ON_FALSE(frame->index < BSP_CAMERA_BUFFER_COUNT, ESP_ERR_INVALID_ARG,
                        TAG, "invalid camera buffer index: %u", (unsigned int)frame->index);
    struct v4l2_buffer buf = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
        .index = frame->index,
    };
    return bsp_camera_video_ioctl(camera->video_fd, VIDIOC_QBUF, &buf, "QBUF");
}

esp_err_t bsp_camera_get_format(bsp_camera_t *camera, bsp_camera_format_t *out_format)
{
    ESP_RETURN_ON_FALSE(camera && out_format, ESP_ERR_INVALID_ARG, TAG, "invalid camera format argument");
    *out_format = camera->format;
    return ESP_OK;
}

esp_err_t bsp_camera_close(bsp_camera_t *camera)
{
    if (!camera) {
        return ESP_OK;
    }

    if (camera->started) {
        (void)bsp_camera_stop(camera);
    }

    for (int i = 0; i < BSP_CAMERA_BUFFER_COUNT; i++) {
        if (camera->video_buffer[i]) {
            (void)munmap(camera->video_buffer[i], camera->video_buffer_length[i]);
            camera->video_buffer[i] = NULL;
        }
    }
    if (camera->video_fd >= 0) {
        (void)close(camera->video_fd);
        camera->video_fd = -1;
    }
    if (camera->video_initialized) {
        (void)esp_video_deinit_with_flags(ESP_VIDEO_INIT_FLAGS_DVP);
        camera->video_initialized = false;
    }
    heap_caps_free(camera);
    return ESP_OK;
}

/* ==========================================================================
 * Display
 * ========================================================================== */

esp_err_t bsp_display_backlight_on(void)
{
    return bsp_config_output_gpio(BSP_LCD_BACKLIGHT, 1);
}

esp_err_t bsp_display_backlight_off(void)
{
    return bsp_config_output_gpio(BSP_LCD_BACKLIGHT, 0);
}

esp_err_t bsp_display_new(const bsp_display_config_t *config, esp_lcd_panel_handle_t *ret_panel)
{
    ESP_RETURN_ON_FALSE(ret_panel, ESP_ERR_INVALID_ARG, TAG, "panel handle output is null");

    if (s_lcd_panel) {
        *ret_panel = s_lcd_panel;
        return ESP_OK;
    }

    bsp_display_config_t active_config = config ? *config : bsp_display_get_default_config();
    uint8_t num_fbs = esp_lv_adapter_get_required_frame_buffer_count(active_config.tear_avoid_mode,
                                                                     active_config.rotation);
    ESP_RETURN_ON_FALSE(num_fbs > 0 && num_fbs <= ESP_RGB_LCD_PANEL_MAX_FB_NUM,
                        ESP_ERR_INVALID_ARG, TAG, "invalid RGB frame buffer count: %u",
                        (unsigned int)num_fbs);

    ESP_LOGI(TAG, "Initializing RGB LCD: %dx%d RGB565, pclk=%d Hz, fb_count=%u",
             BSP_LCD_H_RES, BSP_LCD_V_RES, BSP_LCD_PIXEL_CLOCK_HZ, (unsigned int)num_fbs);

    ESP_RETURN_ON_ERROR(bsp_display_backlight_off(), TAG, "turn off backlight failed");

    esp_lcd_rgb_panel_config_t panel_config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = BSP_LCD_PIXEL_CLOCK_HZ,
            .h_res = BSP_LCD_H_RES,
            .v_res = BSP_LCD_V_RES,
            .hsync_pulse_width = BSP_LCD_HSYNC_PULSE_WIDTH,
            .hsync_back_porch = BSP_LCD_HSYNC_BACK_PORCH,
            .hsync_front_porch = BSP_LCD_HSYNC_FRONT_PORCH,
            .vsync_pulse_width = BSP_LCD_VSYNC_PULSE_WIDTH,
            .vsync_back_porch = BSP_LCD_VSYNC_BACK_PORCH,
            .vsync_front_porch = BSP_LCD_VSYNC_FRONT_PORCH,
            .flags = {
                .pclk_active_neg = true,
            },
        },
        .data_width = BSP_LCD_DATA_WIDTH,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = num_fbs,
        /* bounce 恢复（2026-11-22 晚）：纯 fb 在训练负载下 underrun 回归（109 次）
         * 导致快速漂移；bounce 能杜绝 underrun，但需要 VSYNC 相位重锚（见
         * components/esp_lcd/rgb/esp_lcd_panel_rgb.c 的 [PROJECT PATCH]）。 */
        /* 2 行 * 800 px * 2 B = 3200 B：满足 fb_size % bb_size == 0
         * （768000/3200 = 240 次 EOF/帧，偶数，bounce 双缓冲奇偶性安全），
         * 也是 dma_burst_size(128) 的整数倍（25 个 burst）。
         * VSYNC 重锚的残余误差 = 1 个 bounce 缓冲 = 2 行，5 行会肉眼看得出。 */
        .bounce_buffer_size_px = 2 * BSP_LCD_H_RES,
        .dma_burst_size = 128,
        .hsync_gpio_num = BSP_LCD_HSYNC,
        .vsync_gpio_num = BSP_LCD_VSYNC,
        .de_gpio_num = BSP_LCD_DE,
        .pclk_gpio_num = BSP_LCD_PCLK,
        .disp_gpio_num = BSP_LCD_DISP_EN,
        .flags = {
            .fb_in_psram = true,
        },
    };
    bsp_display_fill_data_gpio_nums(panel_config.data_gpio_nums);

    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&panel_config, &panel), TAG, "create RGB panel failed");

    esp_err_t ret = esp_lcd_panel_reset(panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "reset RGB panel failed (%s)", esp_err_to_name(ret));
        esp_lcd_panel_del(panel);
        return ret;
    }

    ret = esp_lcd_panel_init(panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "init RGB panel failed (%s)", esp_err_to_name(ret));
            esp_lcd_panel_del(panel);
        return ret;
    }

    ret = bsp_display_backlight_on();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "turn on backlight failed (%s)", esp_err_to_name(ret));
        esp_lcd_panel_del(panel);
        return ret;
    }

    s_lcd_panel = panel;
    s_lcd_config = active_config;
    s_lcd_config_valid = true;
    *ret_panel = panel;

    ESP_LOGI(TAG, "RGB LCD initialized");
    return ESP_OK;
}

lv_display_t *bsp_display_start(void)
{
    return bsp_display_start_with_config(NULL);
}

lv_display_t *bsp_display_start_with_config(const bsp_display_config_t *config)
{
    if (s_lvgl_display) {
        return s_lvgl_display;
    }

    bsp_display_config_t active_config = config ? *config : bsp_display_get_default_config();

    esp_err_t ret = bsp_display_new(&active_config, &s_lcd_panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "display panel init failed (%s)", esp_err_to_name(ret));
        return NULL;
    }
    if (s_lcd_config_valid) {
        active_config = s_lcd_config;
    }

    if (!esp_lv_adapter_is_initialized()) {
        esp_lv_adapter_config_t adapter_config = ESP_LV_ADAPTER_DEFAULT_CONFIG();
        if (active_config.task_stack_size > 0) {
            adapter_config.task_stack_size = active_config.task_stack_size;
        }
        /* FreeType CJK glyph rendering needs a generous LVGL stack; put it in
         * PSRAM so it does not consume scarce internal RAM. (The Kconfig option
         * is not wired into the adapter default config, so set it explicitly.) */
        adapter_config.stack_in_psram = true;
        /* [PROJECT TWEAK 2026-11-24 · 已回滚] 这里曾把 tick_period_ms 改成 5，
         * 目的是降低 esp_timer 的唤醒频率。实测无效：esp_timer 占用从 36.9% 只变到
         * 36.0%（训练页），主界面在 lvgl=0.7% 时它仍是 35.0%（docs §15.26）。
         * 说明那 35% 与 LVGL tick 无关，更像是
         * CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER 自身（每
         * APP_CFG_USAGE_LOG_PERIOD_MS 采样一次计量）的开销。
         * 保持适配器默认的 1 ms tick。 */
        ret = esp_lv_adapter_init(&adapter_config);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "LVGL adapter init failed (%s)", esp_err_to_name(ret));
            return NULL;
        }
    }

    esp_lv_adapter_display_config_t display_config = ESP_LV_ADAPTER_DISPLAY_RGB_DEFAULT_CONFIG(
                s_lcd_panel, NULL, BSP_LCD_H_RES, BSP_LCD_V_RES, active_config.rotation);
    display_config.tear_avoid_mode = active_config.tear_avoid_mode;
    if (active_config.buffer_height > 0) {
        display_config.profile.buffer_height = active_config.buffer_height;
    }
    display_config.profile.enable_ppa_accel = active_config.enable_ppa_accel;
    /* Keep the (large) LVGL draw buffer in PSRAM. Internal RAM is scarce on this
     * design (camera, audio, USB, LVGL objects all compete for it) and the draw
     * buffer alone would consume ~256 KB of internal SRAM otherwise. */
    display_config.profile.use_psram = true;

    s_lvgl_display = esp_lv_adapter_register_display(&display_config);
    if (!s_lvgl_display) {
        ESP_LOGE(TAG, "register RGB display to LVGL adapter failed");
        return NULL;
    }

    if (!active_config.enable_touch) {
        ESP_LOGW(TAG, "Touch init skipped by display configuration");
    } else {
        ret = bsp_touch_new(active_config.rotation, &s_touch);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "touch init failed (%s), continue without touch", esp_err_to_name(ret));
        } else {
            esp_lv_adapter_touch_config_t touch_config = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(s_lvgl_display, s_touch);
            /* The controller reports coordinates in the range of its own panel
             * config; map that onto the panel so every pixel can be reached. */
            bsp_touch_get_adapter_scale(active_config.rotation, &touch_config.scale.x, &touch_config.scale.y);
            s_touch_indev = esp_lv_adapter_register_touch(&touch_config);
            if (!s_touch_indev) {
                ESP_LOGW(TAG, "register touch to LVGL adapter failed");
            } else {
                /* [PROJECT MOD 2026-11-26] 触摸读取降频（见 BSP_TOUCH_INDEV_PERIOD_MS）。
                 * 必须在 LVGL 锁内改 timer：adapter 的注册只覆盖创建，不持有锁。 */
                if (esp_lv_adapter_lock(-1) == ESP_OK) {
                    lv_timer_t *read_timer = lv_indev_get_read_timer(s_touch_indev);
                    if (read_timer != NULL) {
                        lv_timer_set_period(read_timer, BSP_TOUCH_INDEV_PERIOD_MS);
                        ESP_LOGI(TAG, "touch indev read period set to %d ms", BSP_TOUCH_INDEV_PERIOD_MS);
                    }
                    esp_lv_adapter_unlock();
                }
            }
        }
    }

    ret = esp_lv_adapter_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LVGL adapter start failed (%s)", esp_err_to_name(ret));
        esp_lv_adapter_unregister_display(s_lvgl_display);
        s_lvgl_display = NULL;
        return NULL;
    }

    ESP_LOGI(TAG, "Display registered to esp_lvgl_adapter");
    return s_lvgl_display;
}

lv_display_t *bsp_display_get(void)
{
    return s_lvgl_display;
}

esp_lcd_panel_handle_t bsp_display_get_panel(void)
{
    return s_lcd_panel;
}

lv_indev_t *bsp_display_get_input_dev(void)
{
    return s_touch_indev;
}

bool bsp_display_lock(int32_t timeout_ms)
{
    return esp_lv_adapter_lock(timeout_ms) == ESP_OK;
}

void bsp_display_unlock(void)
{
    esp_lv_adapter_unlock();
}

/* ==========================================================================
 * SD Card
 * ========================================================================== */

static bsp_sdcard_config_t bsp_sdcard_get_default_config(void)
{
    const bsp_sdcard_config_t config = BSP_SDCARD_DEFAULT_CONFIG();
    return config;
}

static esp_err_t bsp_sdcard_set_power(bool on)
{
    if (BSP_SD_CTRL == GPIO_NUM_NC) {
        return ESP_OK;
    }

    int level = on ? BSP_SD_CTRL_ACTIVE_LEVEL : BSP_SD_CTRL_INACTIVE_LEVEL;
    ESP_LOGI(TAG, "%s SD card power/control GPIO%d, level=%d",
             on ? "Enable" : "Disable", BSP_SD_CTRL, level);
    if (!s_sdcard_power_gpio_initialized) {
        ESP_RETURN_ON_ERROR(bsp_config_output_gpio(BSP_SD_CTRL, level),
                            TAG, "configure SD card power/control GPIO failed");
        s_sdcard_power_gpio_initialized = true;
        return ESP_OK;
    }

    return gpio_set_level(BSP_SD_CTRL, level);
}

esp_err_t bsp_sdcard_mount(const bsp_sdcard_config_t *config, sdmmc_card_t **out_card)
{
    ESP_RETURN_ON_FALSE(!s_sdcard, ESP_ERR_INVALID_STATE, TAG, "SD card already mounted");

    bsp_sdcard_config_t active_config = config ? *config : bsp_sdcard_get_default_config();
    if (!active_config.mount_point) {
        active_config.mount_point = BSP_SDCARD_MOUNT_POINT;
    }
    if (active_config.max_files == 0) {
        active_config.max_files = BSP_SDCARD_MAX_FILES;
    }
    if (active_config.allocation_unit_size == 0) {
        active_config.allocation_unit_size = BSP_SDCARD_ALLOC_UNIT_SIZE;
    }
    if (active_config.max_freq_khz == 0) {
        active_config.max_freq_khz = BSP_SDCARD_MAX_FREQ_KHZ;
    }

    ESP_RETURN_ON_ERROR(bsp_sdcard_set_power(true), TAG, "SD card power on failed");

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = active_config.max_freq_khz;
    host.flags &= ~(SDMMC_HOST_FLAG_1BIT | SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_8BIT);
    host.flags |= SDMMC_HOST_FLAG_4BIT;
    if ((active_config.max_freq_khz == SDMMC_FREQ_SDR50) || (active_config.max_freq_khz == SDMMC_FREQ_SDR104)) {
        host.flags &= ~SDMMC_HOST_FLAG_DDR;
    }
    host.unaligned_multi_block_rw_max_chunk_size = 8;

    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = BSP_SDCARD_BUS_WIDTH;
    slot_config.cd = SDMMC_SLOT_NO_CD;
    slot_config.wp = SDMMC_SLOT_NO_WP;
    slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    if (active_config.max_freq_khz > SDMMC_FREQ_HIGHSPEED) {
        slot_config.flags |= SDMMC_SLOT_FLAG_UHS1;
    }
#ifdef CONFIG_SOC_SDMMC_USE_GPIO_MATRIX
    slot_config.clk = BSP_SD_CLK;
    slot_config.cmd = BSP_SD_CMD;
    slot_config.d0 = BSP_SD_D0;
    slot_config.d1 = BSP_SD_D1;
    slot_config.d2 = BSP_SD_D2;
    slot_config.d3 = BSP_SD_D3;
#endif

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = active_config.format_if_mount_failed,
        .max_files = active_config.max_files,
        .allocation_unit_size = active_config.allocation_unit_size,
    };

    ESP_LOGI(TAG, "Mount SD card: mount=%s, width=%d, freq=%d kHz, uhs1=%d, CLK=%d CMD=%d D0=%d D1=%d D2=%d D3=%d",
             active_config.mount_point,
             slot_config.width,
             host.max_freq_khz,
             !!(slot_config.flags & SDMMC_SLOT_FLAG_UHS1),
             BSP_SD_CLK,
             BSP_SD_CMD,
             BSP_SD_D0,
             BSP_SD_D1,
             BSP_SD_D2,
             BSP_SD_D3);

    esp_err_t ret = esp_vfs_fat_sdmmc_mount(active_config.mount_point, &host, &slot_config, &mount_config, &s_sdcard);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SD card mount failed (%s)", esp_err_to_name(ret));
        return ret;
    }

    s_sdcard_mount_point = active_config.mount_point;
    if (out_card) {
        *out_card = s_sdcard;
    }
    sdmmc_card_print_info(stdout, s_sdcard);
    return ESP_OK;
}

esp_err_t bsp_sdcard_unmount(void)
{
    if (!s_sdcard) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(esp_vfs_fat_sdcard_unmount(s_sdcard_mount_point, s_sdcard),
                        TAG, "SD card unmount failed");
    s_sdcard = NULL;
    s_sdcard_mount_point = BSP_SDCARD_MOUNT_POINT;
    return bsp_sdcard_set_power(false);
}

sdmmc_card_t *bsp_sdcard_get_card(void)
{
    return s_sdcard;
}

const char *bsp_sdcard_get_mount_point(void)
{
    return s_sdcard_mount_point;
}
