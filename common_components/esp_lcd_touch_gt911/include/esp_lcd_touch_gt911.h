/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ESP LCD touch: GT911 (Goodix) for the 4.3" 800x480 RGB module
 *
 * The touch controller of the RGB module answers with the product id "911" at
 * 0x8140 and is driven here through the GT9xxx register set of the 正点原子
 * reference driver (`gt9xxx.c` of the car LCD acceptance project) - the driver
 * this module was verified with.
 *
 * Two things make this driver different from the vendored `esp_lcd_touch_*`
 * components of the component registry:
 *
 * 1. **Own I2C device, not an `esp_lcd_panel_io_i2c` one.** `esp_lcd_panel_io_i2c`
 *    creates its device with the driver's default SCL wait of 2500 us and has no
 *    field to raise it, which is not enough for this controller on the shared
 *    bus of this board (a bus error is reported as soon as the controller holds
 *    SCL a little longer). This driver creates its own `i2c_master` device and
 *    takes the tolerance from @ref esp_lcd_touch_gt911_bus_config_t.
 * 2. **The controller reset can be owned by this driver.** A GT9xxx latches its
 *    I2C address from the level of INT while RST is released, so reset and
 *    address have to be driven together - see
 *    @ref esp_lcd_touch_gt911_bus_config_t::dev_addr. A caller that hands RST
 *    and INT over through the bus configuration gets the driver to reset the
 *    controller itself, to probe both addresses it can latch and to keep
 *    whichever one answered; a caller that owns the reset (the BSP did, and
 *    still may) leaves both pins at GPIO_NUM_NC and keeps the previous
 *    behaviour. Pins given to the driver are also used to bring the controller
 *    back when it stops answering at run time: a controller that resets itself
 *    re-latches its address from the level of INT, which on this board is not
 *    necessarily the level that was strapped at power-up (nothing pulls that
 *    line), so the driver resets it, probes 0x14 and 0x5D again and takes over
 *    the address that answers - see
 *    @ref esp_lcd_touch_gt911_bus_config_t::recover_after_failures.
 *
 * After a reset that the caller has done (>= 100 ms before the first transfer,
 * the controller loads its panel configuration from flash), this driver
 *   - reads the IC version block and checks the product id,
 *   - runs the software reset of the reference driver (0x8040 = 2 -> 0x8040 = 0)
 *     and releases a stale report (0x814E = 0),
 *   - reads the 184-byte panel config (0x8047..) and writes it back from
 *     @ref esp_lcd_touch_gt911_config_fallback only when the controller has no
 *     usable one (version 0 or checksum mismatch), with the save flag at 0x8100
 *     set to 0 (RAM only: the controller's own flash is never written),
 *   - reads the panel's own X/Y output range (0x8048..0x804B) and reports it
 *     through @ref esp_lcd_touch_gt911_get_geometry() so the BSP can map the
 *     touch range onto the display.
 *
 * Reading is the standard `esp_lcd_touch` flow (`esp_lcd_touch_read_data()` +
 * `esp_lcd_touch_get_data()`), so the mirror/swap flags of
 * `esp_lcd_touch_config_t` are applied by the base component as usual. The
 * report layout is the one of the reference driver: 0x814E is the header
 * (bit7 = report ready, bits3-0 = number of points) followed by 8 bytes per
 * point at 0x814F, and a report carries **no** trailing key value and **no**
 * checksum.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief I2C address the controller latches when INT is LOW while its reset is
 *        released (the default strap of the Goodix documentation)
 */
#define ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS     (0x5D)

/**
 * @brief The other address a GT911 can latch: INT HIGH while its reset is
 *        released (the strap the reference driver of this module uses)
 *
 * Which of the two a board answers on is decided by the level of INT at the
 * moment RST is released - and that level has to be the level the line has in
 * normal operation, because a controller that resets itself re-latches its
 * address from it (see @ref esp_lcd_touch_gt911_bus_config_t). Read both with
 * the address probe this driver logs after every reset instead of assuming one.
 */
#define ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_ALT (0x14)

/**
 * @brief Let the driver derive the INT strap level from the address
 *
 * For @ref esp_lcd_touch_gt911_bus_config_t::strap_level: 0x14 is latched with
 * INT high, 0x5D with INT low.
 */
#define ESP_LCD_TOUCH_GT911_STRAP_FROM_ADDRESS (0xFF)

/**
 * @brief Default SCL wait tolerance of this driver (us)
 *
 * The value this board needs: the controller holds SCL longer than the 2500 us
 * the `esp_lcd_panel_io_i2c` device of the component registry is stuck with
 * (see the file comment).
 */
#define ESP_LCD_TOUCH_GT911_SCL_WAIT_US        (30000)

/**
 * @brief Bus configuration of the GT911 device this driver creates
 */
typedef struct {
    uint8_t dev_addr;                 /*!< I2C address the controller latched (0x14 or 0x5D) */
    uint32_t scl_speed_hz;            /*!< SCL frequency; 100 kHz is what this bus is verified at */
    uint32_t scl_wait_us;             /*!< SCL hold tolerance in us; 0 = ESP_LCD_TOUCH_GT911_SCL_WAIT_US */
    uint32_t transaction_timeout_ms;  /*!< Timeout of a single transfer in ms; 0 = 100 ms. It is also the
                                           time a transfer waits for the shared bus, so it has to cover the
                                           longest transfer of the other devices on it (the camera SCCB of
                                           this board, which is read/written in bursts) */

    /* --- Optional: reset and recovery (leave the pins at GPIO_NUM_NC to keep
     *     the reset with the caller, which is what this driver did before) --- */
    gpio_num_t rst_gpio_num;          /*!< Controller reset, active low; GPIO_NUM_NC = the caller resets */
    gpio_num_t int_gpio_num;          /*!< INT: the address strap while RST is released, the interrupt
                                           line afterwards; GPIO_NUM_NC = the caller straps the address */
    uint8_t strap_level;              /*!< Level INT carries while RST is released: 0 = 0x5D, 1 = 0x14,
                                           ESP_LCD_TOUCH_GT911_STRAP_FROM_ADDRESS = from dev_addr */
    uint8_t alt_dev_addr;             /*!< The other address to probe after a reset; 0 = the other of 0x14/0x5D */
    uint8_t recover_after_failures;   /*!< Failed transfers of the controller in a row that trigger the
                                           reset-and-probe recovery described at the top of this file;
                                           0 = ESP_LCD_TOUCH_GT911_RECOVER_DEFAULT, 0xFF = never */
    uint32_t idle_poll_interval_ms;   /*!< Minimum time between two reads while no touch is reported
                                           (the caller keeps calling read_data at its own rate; this only
                                           limits the traffic on the shared bus); 0 = no limit */
    uint32_t reset_release_ms;        /*!< Time between releasing RST and the first transfer: the controller
                                           loads its panel config from flash in that window; 0 = 200 ms */
    gpio_num_t sda_gpio_num;          /*!< Bus SDA, only read for the diagnostic log of the recovery;
                                           GPIO_NUM_NC = not reported */
    gpio_num_t scl_gpio_num;          /*!< Bus SCL, same as sda_gpio_num */
} esp_lcd_touch_gt911_bus_config_t;

/**
 * @brief Number of failed transfers in a row that trigger the recovery
 *
 * Value of @ref esp_lcd_touch_gt911_bus_config_t::recover_after_failures that
 * selects this default.
 */
#define ESP_LCD_TOUCH_GT911_RECOVER_DEFAULT    (5)

/**
 * @brief Value of @ref esp_lcd_touch_gt911_bus_config_t::recover_after_failures
 *        that disables the recovery
 */
#define ESP_LCD_TOUCH_GT911_RECOVER_DISABLED   (0xFF)

/**
 * @brief Default bus configuration of this driver
 *
 * @param addr I2C address the controller latched (0x14 or 0x5D)
 */
#define ESP_LCD_TOUCH_GT911_BUS_CONFIG_DEFAULT(addr) {         \
    .dev_addr = (addr),                                        \
    .scl_speed_hz = 100 * 1000,                                \
    .scl_wait_us = ESP_LCD_TOUCH_GT911_SCL_WAIT_US,            \
    .transaction_timeout_ms = 100,                             \
    .rst_gpio_num = GPIO_NUM_NC,                               \
    .int_gpio_num = GPIO_NUM_NC,                               \
    .strap_level = ESP_LCD_TOUCH_GT911_STRAP_FROM_ADDRESS,     \
    .alt_dev_addr = 0,                                         \
    .recover_after_failures = 0,                               \
    .idle_poll_interval_ms = 0,                                \
    .reset_release_ms = 0,                                     \
    .sda_gpio_num = GPIO_NUM_NC,                               \
    .scl_gpio_num = GPIO_NUM_NC,                               \
}

/**
 * @brief Panel configuration used when the controller has no usable one
 *
 * The 184-byte table of the reference driver of this module (4.3" RGB 800x480,
 * 5 touch points). It is written to 0x8047 with the save flag at 0x8100 = 0, so
 * it only takes effect in the controller's RAM: what the controller carries in
 * its flash is never modified by this driver.
 */
extern const uint8_t esp_lcd_touch_gt911_config_fallback[184];

/**
 * @brief Create a new GT911 touch driver
 *
 * @note The controller must already be out of reset and strapped to
 *       @ref esp_lcd_touch_gt911_bus_config_t::dev_addr, *unless* the bus
 *       configuration carries RST and INT: with those two pins the driver does
 *       the cold reset, probes both addresses the controller can latch and uses
 *       the one that answered. `config->rst_gpio_num` and `config->int_gpio_num`
 *       stay `GPIO_NUM_NC` either way: they belong to the base component, which
 *       would reset the controller with them and wait for an interrupt edge
 *       instead of leaving the polling to the caller (this driver is polled, no
 *       interrupt is registered).
 *
 * @param[in]  bus         I2C master bus the controller hangs on (shared with
 *                         the camera SCCB and the audio codec on this board)
 * @param[in]  bus_config  Address, speed and SCL tolerance of this controller
 * @param[in]  config      Touch panel configuration (range and mirror/swap flags)
 * @param[out] ret_tp      Touch panel handle, allocated by this driver
 * @return
 *      - ESP_OK: on success
 *      - ESP_ERR_NOT_FOUND: a controller answered, but it is not a GT9xxx
 *      - ESP_ERR_INVALID_ARG / ESP_ERR_NO_MEM / ESP_ERR_xxx from the I2C access
 */
esp_err_t esp_lcd_touch_new_i2c_gt911(i2c_master_bus_handle_t bus,
                                      const esp_lcd_touch_gt911_bus_config_t *bus_config,
                                      const esp_lcd_touch_config_t *config,
                                      esp_lcd_touch_handle_t *ret_tp);

/**
 * @brief Get the X/Y output range the controller carries in its panel config
 *
 * A GT911 reports coordinates in the range it was programmed for, which can be
 * larger than the 800x480 of this module. The caller maps that range onto the
 * display; the handle's own `config.x_max`/`config.y_max` (used for mirroring)
 * are already set to it.
 *
 * @param[in]  tp     Touch panel handle
 * @param[out] x_max  X output range, 0 when the controller reported none
 * @param[out] y_max  Y output range, 0 when the controller reported none
 * @return
 *      - ESP_OK: the range above is the controller's own
 *      - ESP_ERR_NOT_FOUND: the controller reported no usable range
 *      - ESP_ERR_INVALID_ARG: a pointer was NULL
 */
esp_err_t esp_lcd_touch_gt911_get_geometry(esp_lcd_touch_handle_t tp, uint16_t *x_max, uint16_t *y_max);

/**
 * @brief Get the I2C address this driver currently talks to
 *
 * The address can differ from the one the bus configuration asked for: the
 * driver probes both addresses a controller can latch after every reset, and it
 * keeps the one that answered (see the recovery note at the top of this file).
 *
 * @param[in]  tp     Touch panel handle
 * @param[out] addr   Address the device of this driver is created on
 * @return
 *      - ESP_OK: on success
 *      - ESP_ERR_INVALID_ARG: a pointer was NULL
 *      - ESP_ERR_INVALID_STATE: the driver state is missing
 */
esp_err_t esp_lcd_touch_gt911_get_address(esp_lcd_touch_handle_t tp, uint8_t *addr);

/**
 * @brief Reset the controller on demand and take over the address that answers
 *
 * The same sequence the driver runs by itself after
 * @ref esp_lcd_touch_gt911_bus_config_t::recover_after_failures failed
 * transfers, for a caller that wants to try it earlier (a touch that stays dead
 * after a screen change, a test hook, ...): RST/INT are pulsed with INT held at
 * the strap level, both candidate addresses are probed and the bring-up
 * (product id, soft reset, panel config) is repeated on the address that
 * answered. It blocks for up to ~1 s, so it must not run in a task that has to
 * stay responsive.
 *
 * @param[in]  tp  Touch panel handle
 * @return
 *      - ESP_OK: the controller answers again
 *      - ESP_ERR_INVALID_STATE: the bus configuration carries no RST/INT pin
 *      - ESP_ERR_NOT_FOUND: no address answered after the resets
 *      - ESP_ERR_INVALID_ARG: the handle or the driver state was NULL
 */
esp_err_t esp_lcd_touch_gt911_recover(esp_lcd_touch_handle_t tp);

/**
 * @brief Diagnostics of the INT-gated read path (project addition)
 *
 * A GT911 raises INT while a report is waiting and drops it once the host has
 * read 0x814E and written 0 back, so the driver now skips the whole I2C
 * transaction while INT is low (only while nothing is touched). A watchdog
 * forces one real read at least every 500 ms so a wrong polarity assumption
 * cannot lock the touch out.
 *
 * @param[in]  tp         Touch panel handle
 * @param[out] skipped    Reads not issued because INT said "idle" (may be NULL)
 * @param[out] reads      Reads actually issued (may be NULL)
 * @param[out] forced     Reads issued by the 500 ms watchdog (may be NULL)
 * @param[out] int_level  INT level right now, -1 when no INT pin (may be NULL)
 * @return
 *      - ESP_OK: on success
 *      - ESP_ERR_INVALID_ARG: the handle was NULL
 *      - ESP_ERR_INVALID_STATE: the driver state is missing
 */
esp_err_t esp_lcd_touch_gt911_get_int_gate_stats(esp_lcd_touch_handle_t tp,
                                                 uint32_t *skipped, uint32_t *reads,
                                                 uint32_t *forced, int *int_level);


#ifdef __cplusplus
}
#endif
