# ESP LCD Touch GT911 (Korvo local component)

Touch driver for the Goodix **GT911** of the 4.3" 800x480 RGB module used on the
` ESP32_S31_RedHare5` board. It is a port of the driver this module was verified
with: `gt9xxx.c` / `touch.c` of the 正点原子 (ALIENTEK) car LCD acceptance
project, whose bring-up order and timings are reproduced here step by step.

| Touch controller | Interface | Component name | Register map |
| :--------------: | :-------: | :------------: | :----------- |
| GT911            | I2C       | `esp_lcd_touch_gt911` | Goodix GT911 programming guide, section 3 (same table as the 正点原子 `gt9xxx.c`) |

## What the port keeps from the reference driver

| Reference driver (`gt9xxx.c`) | This component |
| :---------------------------- | :------------- |
| `gt9xxx_reset()`: INT driven as an output, RST low 10 ms, RST released, **120 ms** wait, INT back to a floating input | *Not here:* the BSP owns RST and INT (see below) - the address strap and the reset cannot be split from each other |
| product id read at `0x8140`, accepted ids `911` / `9147` / `1158` / `9271`, up to 3 cold resets | `gt911_read_product_id()`, same accepted ids; the BSP repeats the reset+probe up to 3 times |
| `0x8040 = 2` (software reset), 120 ms, `0x8040 = 0`, 120 ms, `0x814E = 0` | `gt911_soft_reset()` (200 ms instead of 120 ms - the reference notes that 10 ms was measured to be too short) |
| `gt9xxx_cfg_check()`: 184-byte config at `0x8047`, checksum vs `0x80FF`, fallback table with `0x8100 = 0` when the config is unusable | `gt911_config_check()` and `esp_lcd_touch_gt911_config_fallback` (the reference's table, Xmax/Ymax = 800/480) |
| `gt9xxx_scan()`: `0x814E` bit7 + point count in bits3-0, 8 bytes per point at `0x814F` | `gt911_read_data()` / `gt911_get_xy()` |
| `i2c_master_cmd_begin()` with a 1000 ms timeout (very tolerant to a stretched SCL) | own `i2c_master` device with `scl_wait_us = 30000` - see below |

## Why the controller is reached through this component's own I2C device

`esp_lcd_panel_io_i2c` builds its `i2c_master` device with `scl_wait_us = 0`,
i.e. the IDF default of 2500 us, and its configuration struct has no field to
raise it. This controller holds SCL longer than that on the shared bus of this
board (touch + camera SCCB + audio codec), and the transfer is then reported as
a bus error. The component therefore creates its own device on the bus the
caller passes in and takes the tolerance from
`esp_lcd_touch_gt911_bus_config_t.scl_wait_us` (default 30000 us).

## Why the BSP resets the controller itself

A GT9xxx latches its I2C address from the level of **INT while RST is released**:
INT high -> `0x14`, INT low -> `0x5D`. Only the caller can drive INT during the
reset, so the BSP does the whole sequence (and repeats it, because a floating INT
gives a random address on roughly two out of three power-ups) and passes the
address it latched in `esp_lcd_touch_gt911_bus_config_t.dev_addr`. This driver
never touches RST or INT, and `esp_lcd_touch_config_t.rst_gpio_num` /
`.int_gpio_num` are expected to be `GPIO_NUM_NC` (the BSP polls through the LVGL
adapter instead of waiting for an INT edge).

## Usage

```c
#include "esp_lcd_touch_gt911.h"

/* The BSP has reset the controller with INT high (address 0x14) already. */
esp_lcd_touch_gt911_bus_config_t bus_cfg = ESP_LCD_TOUCH_GT911_BUS_CONFIG_DEFAULT(0x14);

esp_lcd_touch_config_t tp_cfg = {
    .x_max = 800,
    .y_max = 480,
    .rst_gpio_num = GPIO_NUM_NC,   /* the BSP owns the reset */
    .int_gpio_num = GPIO_NUM_NC,   /* polled from the LVGL adapter */
    .levels = { .reset = 0, .interrupt = 0 },
    .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
};

esp_lcd_touch_handle_t tp;
ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_gt911(i2c_bus, &bus_cfg, &tp_cfg, &tp));

/* Optional: the controller's own output range (for the scale on the display) */
uint16_t x_max, y_max;
if (esp_lcd_touch_gt911_get_geometry(tp, &x_max, &y_max) == ESP_OK) { /* ... */ }
```

Reading is the standard `esp_lcd_touch` flow (`esp_lcd_touch_read_data()` +
`esp_lcd_touch_get_data()`), so the mirror/swap flags of the configuration are
applied by the base component.

## Registers this component touches

| Register | R/W | Meaning |
| :------: | :-: | :------ |
| `0x8040` | W   | command: 2 = software reset, 0 = end of the reset |
| `0x8047` | R/W | panel config table, 184 bytes (`+1..+4` = X/Y output max) |
| `0x80FF` | R/W | config checksum + save flag (`0x8100`), written together with it |
| `0x8140` | R   | IC version block (11 bytes), product id `"911"` is checked here |
| `0x814E` | R/W | report header: bit7 buffer ready, bits3-0 point count; writing 0 releases the buffer |
| `0x814F` | R   | point 1 block, 8 bytes per point |

`0x8100` is always written as 0 by this component: the fallback table lives in
the controller's RAM and its own flash is never modified.
