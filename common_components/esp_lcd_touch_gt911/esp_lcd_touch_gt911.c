/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief GT911 touch driver for the 4.3" 800x480 RGB module of the
 *        ESP32-S31-Korvo board (see esp_lcd_touch_gt911.h)
 *
 * Register map (Goodix GT911 programming guide section 3, and the 正点原子
 * reference driver `gt9xxx.c` this port follows):
 *
 *   0x8040 command register (2 = software reset, 0 = end of the reset)
 *   0x8047 panel config table, 184 bytes (0x8047..0x80FE)
 *           +1..+2 X output max, +3..+4 Y output max (both little endian)
 *   0x80FF config checksum (complement of the 184-byte sum), 0x8100 save flag
 *   0x8140 IC version block, 11 bytes: product id ("911" here, zero padded),
 *           patch id, mask id, sensor id
 *   0x814E report header: bit7 buffer ready, bits3-0 number of points
 *   0x814F point 1: track id (low nibble), X LE16, Y LE16, size LE16, reserved
 *
 * A report is "1 + 8 * points" bytes from 0x814E and ends with the last point's
 * reserved byte: no trailing key value and no checksum (that is the GT1151 form
 * this driver does not implement).
 */

#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "gt911";

/* --- Registers ------------------------------------------------------------ */
#define GT911_COMMAND_REG              (0x8040)
#define GT911_COMMAND_SOFT_RESET       (0x02)
#define GT911_COMMAND_END_RESET        (0x00)
#define GT911_CONFIG_REG               (0x8047)
#define GT911_OUTPUT_MAX_REG           (0x8048)  /* X max LE16, then Y max LE16 */
#define GT911_CONFIG_CHECKSUM_REG      (0x80FF)  /* checksum + save flag, 2 bytes */
#define GT911_PRODUCT_ID_REG           (0x8140)
#define GT911_STATUS_REG               (0x814E)
#define GT911_STATUS_READY             (0x80)    /*!< bit7: a report is waiting */
#define GT911_STATUS_COUNT_MASK        (0x0F)    /*!< bits3-0: number of points */
#define GT911_POINT_REG                (0x814F)  /*!< point 1, 8 bytes per point */

#define GT911_PRODUCT_ID_LEN           (11)
#define GT911_CONFIG_LEN               (184)     /*!< 0x8047..0x80FE */
#define GT911_CONFIG_CHUNK_LEN         (16)      /*!< size of one config read */
#define GT911_POINT_BYTES              (8)       /*!< one touch point */
#define GT911_MAX_TOUCH_POINTS         (5)       /*!< 5-point glass */
#define GT911_REPORT_BYTES(points)     (1 + GT911_POINT_BYTES * (points))
/* Byte offsets inside one point block starting at 0x814F. */
#define GT911_POINT_TRACK_ID_OFFSET    (0)
#define GT911_POINT_X_OFFSET           (1)
#define GT911_POINT_Y_OFFSET           (3)
#define GT911_POINT_SIZE_OFFSET        (5)

/* Time the controller needs after a reset or a config write before it answers /
 * uses the new table. The reference driver waits >= 100 ms after both (10 ms was
 * measured to be too short for the reset).
 * 2026-11-24: 200 -> 300 ms. 现场偶发 `transfer failed` / `clear bus failed`，
 * 开机阶段又多了一次"模型搬 4 MB 权重到 PSRAM"的电源/总线扰动，
 * 这里把等待放宽到 300 ms（软复位用 2 次，合计 +200 ms 开机时间），
 * 换取控制器在供电刚稳定时不再被过早访问。 */
#define GT911_SETTLE_MS                (300)
/* 2026-11-25: 50 -> 15 ms。
 * 一次 GT911 读最多 18 字节：400 kHz 下约 0.4 ms、100 kHz 下约 1.6 ms，
 * 15 ms 有近 10 倍余量。而失败时这 15 ms 是**同步等待**，直接体现为界面卡顿，
 * 所以宁短勿长 —— 真失败就让它失败，由退避（300/600/…/2000 ms）处理。 */
#define GT911_DEFAULT_XFER_TIMEOUT_MS  (15)
#define GT911_DEFAULT_SCL_WAIT_US      (ESP_LCD_TOUCH_GT911_SCL_WAIT_US)

/* Reset and recovery. The reference driver holds RST low for 10 ms, gives the
 * controller >= 100 ms to load its panel config from flash and retries the whole
 * sequence up to 3 times.
 * 2026-11-24: RST 低电平 20 -> 50 ms、复位释放后 200 -> 500 ms：GT911 的 RST 与
 * BOOT 键 / esptool RTS 共用 GPIO61，上电窗口里该脚电平最容易不干净，
 * 加长低电平与释放后的等待，确保控制器真正完成内部 NVM 加载再通信。 */
#define GT911_RESET_LOW_MS             (50)
#define GT911_DEFAULT_RESET_RELEASE_MS (500)
#define GT911_INT_SETTLE_MS            (10)
#define GT911_RECOVER_ROUNDS           (2)
/* 2026-11-25: 3 -> 2 轮、重试间隔 300 -> 100 ms。
 * 整个恢复是**在 LVGL 任务里同步执行**的：每轮 = RST 拉低 50 ms + 释放后等待
 * （之前是开机用的 500 ms）+ 探活 + 重试间隔，实测一轮接近 1 s，3 轮最坏 2.7 s
 * 界面完全不动 —— 这是"报错造成卡顿"里最大的一块。
 * 现场绝大多数失败是共享总线的瞬时争用（ES8389 / 摄像头 SCCB），控制器本身没死，
 * 1 轮通常就回来了；留 2 轮做第二次机会，仍失败则交给下一个 8 次失败周期。 */
#define GT911_RECOVER_RETRY_MS         (100)
/* 运行期恢复时 RST 释放后的等待。控制器**已经上电**，RST 只是让它重挂 I2C 并
 * 重新读一遍面板配置，不需要开机那 500 ms 的冷启动窗口（参考驱动给的下限是
 * 100 ms，这里取 150 ms 留 50% 余量）。单轮因此从 ~900 ms 降到 ~350 ms。 */
#define GT911_RECOVER_RELEASE_MS       (150)

/* [PROJECT MOD 2026-11-26] I2C 事务计数日志。
 * 必须定义在使用它的 gt911_txn_account()/gt911_txn_log_periodic() 之前，
 * 否则 `#if GT911_TXN_LOG_PERIOD_MS > 0` 会把未定义标识符当作 0，
 * 日志分支静默消失（踩过）。
 *  - GT911_TXN_LOG_PERIOD_MS: 周期汇总一行（0 = 关闭）。
 *  - GT911_LOG_EVERY_TXN   : 1 = 每次事务打一行递增计数（会刷屏，仅排查用）。 */
#define GT911_TXN_LOG_PERIOD_MS       (5000)
#define GT911_LOG_EVERY_TXN           (0)

/* Runtime transfer failures. One retry after a short back-off absorbs the case
 * where another device on the shared bus held it for longer than the transfer
 * timeout; the recovery only counts the failures a retry did not fix.
 * 2026-11-24: 退避 30 -> 100 ms（同总线上还有 ES8389 与摄像头 SCCB）。 */
#define GT911_BUS_BUSY_RETRIES         (1)
#define GT911_BUS_BUSY_BACKOFF_MS      (100)

/* When the controller stops answering, LVGL still asks for a reading every
 * 15 ms. Hammering a dead device at that rate floods the console with an ERROR
 * line per read and drives the reset+probe recovery in a tight loop (the
 * recovery itself blocks the LVGL task for hundreds of ms), which is what can
 * wedge the UI into a reset. Back off exponentially and rate-limit the line:
 * one failed check, then a quiet wait before the next one. */
/* 2026-11-25: 100 -> 300 ms 起始、1000 -> 2000 ms 上限。
 * 现场日志显示失败后 100 ms 就重试，结果往往又撞在同一段总线争用里，
 * 连续 5 次照样攒够、还是触发了整机冷复位恢复（那一步阻塞 LVGL >1 s）。
 * 把静默窗口拉长：第一次失败先让出 300 ms，之后 600/1200/2000 ms。
 * 这些都是"跳过不读"，不阻塞任何任务，反而让 GT911 让出 I2C 给 codec / SCCB。
 * 触摸响应不受影响：有手指时 INT 拉低，门控直接放行，不走这条退避。 */
#define GT911_FAIL_BACKOFF_INIT_MS     (300)
#define GT911_FAIL_BACKOFF_MAX_MS      (2000)
#define GT911_FAIL_LOG_INTERVAL_MS     (5000)

/* Wait before re-reading a header that claims "ready" with 0 points, see
 * gt911_fetch_report(). */
#define GT911_NO_POINTS_CONFIRM_MS     (5)
#define GT911_NO_POINTS_CONFIRMS       (1)

/* Product ids the reference driver of this module accepts (gt9xxx_init(): the
 * GT9xxx family shares the register set of this driver). */
static const char *const gt911_product_ids[] = { "911", "9147", "1158", "9271" };

/* --- Panel configuration used when the controller has none -----------------
 *
 * The 184-byte table of the reference driver of this module (正点原子
 * `gt9xxx_cfg_fallback[]`): the generic GT9xx table with Xmax/Ymax set to
 * 800/480 for this 4.3" RGB module. It is only written when the config the
 * controller carries is unusable (version 0 or checksum mismatch), and always
 * with the save flag 0x8100 = 0, i.e. into the controller's RAM only. */
const uint8_t esp_lcd_touch_gt911_config_fallback[GT911_CONFIG_LEN] = {
    0x60, 0x20, 0x03, 0xE0, 0x01, 0x05, 0x35, 0x00, 0x02, 0x08,
    0x1E, 0x08, 0x50, 0x3C, 0x0F, 0x05, 0x00, 0x00, 0xFF, 0x67,
    0x50, 0x00, 0x00, 0x18, 0x1A, 0x1E, 0x14, 0x89, 0x28, 0x0A,
    0x30, 0x2E, 0xBB, 0x0A, 0x03, 0x00, 0x00, 0x02, 0x33, 0x1D,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x32, 0x00, 0x00,
    0x2A, 0x1C, 0x5A, 0x94, 0xC5, 0x02, 0x07, 0x00, 0x00, 0x00,
    0xB5, 0x1F, 0x00, 0x90, 0x28, 0x00, 0x77, 0x32, 0x00, 0x62,
    0x3F, 0x00, 0x52, 0x50, 0x00, 0x52, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F,
    0x0F, 0x03, 0x06, 0x10, 0x42, 0xF8, 0x0F, 0x14, 0x00, 0x00,
    0x00, 0x00, 0x1A, 0x18, 0x16, 0x14, 0x12, 0x10, 0x0E, 0x0C,
    0x0A, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x29, 0x28, 0x24, 0x22, 0x20, 0x1F, 0x1E, 0x1D,
    0x0E, 0x0C, 0x0A, 0x08, 0x06, 0x05, 0x04, 0x02, 0x00, 0xFF,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF,
};

/* --- TEMP (step 7): the table imported from the board where this panel works -
 *
 * The panel config area of this module reads zeros on every boot of this board -
 * already before anything is reset (see the pre-reset probe below), so the
 * controller never brings up a table here - while the same panel carries a valid
 * factory table (ver 0x5C, checksum 0xB4) under the reference driver on the ATK
 * board. The fallback above is a *generic* table: it holds none of this panel's
 * own parameters, so a run with it in the area says nothing about an engine that
 * only accepts the table the panel was built with. That combination - the real
 * factory table in the area, a finger on the glass - was never tested.
 *
 * So: paste the `GT911 cfg dump (184 bytes, 0X8047..)` block of the ATK monitor
 * log (GT9XXX_CFG_DUMP in gt9xxx.c) into the array below and set
 * TEMP_GT911_USE_IMPORTED_TABLE to 1. Every byte is sent as it comes out of the
 * dump - this driver recomputes the checksum - so the 184 numbers can be pasted
 * unchanged; `python gen_golden_table.py` re-formats and re-checks a paste. The
 * copy below is the fallback, so the switch alone changes nothing.
 *
 * Delete together with the rest of TEMP DIAG.
 * ------------------------------------------------------------------------- */
#define TEMP_GT911_USE_IMPORTED_TABLE  (0)
#define TEMP_GT911_IMPORTED_TABLE_VER  (0x60)   /* version byte of the array below */
#define TEMP_GT911_IMPORTED_TABLE_CHK  (0xC9)   /* checksum (0x80FF) of the array below */
static const uint8_t temp_gt911_imported_table[GT911_CONFIG_LEN] = {
    0x60, 0x20, 0x03, 0xE0, 0x01, 0x05, 0x35, 0x00, 0x02, 0x08, /* 0x8047: version, Xmax, Ymax, points */
    0x1E, 0x08, 0x50, 0x3C, 0x0F, 0x05, 0x00, 0x00, 0xFF, 0x67,
    0x50, 0x00, 0x00, 0x18, 0x1A, 0x1E, 0x14, 0x89, 0x28, 0x0A,
    0x30, 0x2E, 0xBB, 0x0A, 0x03, 0x00, 0x00, 0x02, 0x33, 0x1D,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x32, 0x00, 0x00,
    0x2A, 0x1C, 0x5A, 0x94, 0xC5, 0x02, 0x07, 0x00, 0x00, 0x00,
    0xB5, 0x1F, 0x00, 0x90, 0x28, 0x00, 0x77, 0x32, 0x00, 0x62,
    0x3F, 0x00, 0x52, 0x50, 0x00, 0x52, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F,
    0x0F, 0x03, 0x06, 0x10, 0x42, 0xF8, 0x0F, 0x14, 0x00, 0x00,
    0x00, 0x00, 0x1A, 0x18, 0x16, 0x14, 0x12, 0x10, 0x0E, 0x0C,
    0x0A, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x29, 0x28, 0x24, 0x22, 0x20, 0x1F, 0x1E, 0x1D,
    0x0E, 0x0C, 0x0A, 0x08, 0x06, 0x05, 0x04, 0x02, 0x00, 0xFF,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF,
};

/* --- Private state -------------------------------------------------------- */

/* Everything the driver keeps besides the base handle; the handle itself is
 * `tp->config.driver_data`'s owner (freed by the del callback). */
typedef struct {
    i2c_master_dev_handle_t dev;   /*!< device created by this driver on the shared bus */
    i2c_master_bus_handle_t bus;   /*!< the bus that device hangs on (owned by the caller) */
    uint32_t timeout_ms;           /*!< timeout of one transfer over that device */
    uint32_t scl_speed_hz;         /*!< SCL of the device, for re-creating it in the recovery */
    uint32_t scl_wait_us;          /*!< SCL hold tolerance, same */
    uint16_t panel_x_max;          /*!< X output range the controller carries in its config */
    uint16_t panel_y_max;          /*!< Y output range the controller carries in its config */
    bool geometry_valid;           /*!< the two values above are the controller's own */

    /* --- Reset, address strap and recovery (see esp_lcd_touch_gt911.h) ---- */
    gpio_num_t rst_gpio_num;       /*!< RST when the driver owns the reset, GPIO_NUM_NC otherwise */
    gpio_num_t int_gpio_num;       /*!< INT, same */
    gpio_num_t sda_gpio_num;       /*!< reported by the diagnostic log of the recovery only */
    gpio_num_t scl_gpio_num;       /*!< same */
    uint8_t dev_addr;              /*!< address the device is created on right now */
    uint8_t alt_addr;              /*!< the other address the controller can latch */
    uint8_t strap_level;           /*!< level INT carries while RST is released (0 = 0x5D, 1 = 0x14) */
    uint8_t recover_after_failures;/*!< 0 disables the automatic recovery */
    uint32_t idle_poll_interval_ms;/*!< minimum time between two reads while nothing is touched */
    uint32_t reset_release_ms;     /*!< RST released -> first transfer */
    uint8_t fail_count;            /*!< failed transfers of the controller in a row */
    bool recover_requested;        /*!< the threshold above was reached, run the recovery */
    bool ready;                    /*!< the bring-up is done: the recovery may run */
    bool touching;                 /*!< the last report carried points: no idle throttling */
    bool no_points_logged;         /*!< the "ready but no points" header was reported once */
    bool bus_busy_logged;          /*!< the "shared bus was busy" warning was reported once */
    TickType_t last_poll_tick;     /*!< when the controller was read the last time */

    /* --- Failed-read back-off (see GT911_FAIL_BACKOFF_* above) ------------- */
    TickType_t fail_backoff_until; /*!< earliest tick at which the next check is allowed */
    uint32_t fail_backoff_ms;      /*!< current back-off, doubles up to the configured cap */
    /* [PROJECT MOD] INT-gated reads: when INT says "no report pending" the read is
     * skipped entirely. This timestamp forces one real read at least every
     * GT911_INT_GATE_FORCE_MS so a wrong assumption about the INT polarity (or a
     * strap that leaves INT floating) can never lock the touch out completely. */
    TickType_t int_gate_forced_tick;
    TickType_t fail_log_tick;      /*!< when the last failed-read line was printed */
    bool fail_logged;              /*!< at least one failed-read line was printed */

    /* --- TEMP DIAG (step 1 of the bring-up comparison with the known good
     *     reference driver, remove together with temp_gt911_diag()) ---------- */
    TickType_t diag_tick;          /*!< when the last TEMP DIAG line was printed */
    uint32_t diag_polls_since_log; /*!< polls since that line, proves the polling runs */
    uint8_t diag_status;           /*!< 0x814E of that line, to spot a change at once */
    bool diag_logged;              /*!< at least one TEMP DIAG line was printed */

    /* --- TEMP DIAG (step 2, the one-shot config re-read of gt911_config_probe(),
     *     remove together with that call) ------------------------------------- */
    TickType_t diag_boot_tick;     /*!< when the driver came up, for the one-shot delay */
    bool diag_config_reread_done;  /*!< the read-only config re-read was done */
} gt911_driver_data_t;

static esp_err_t gt911_recover(gt911_driver_data_t *drv);

/* [PROJECT MOD 2026-11-26] I2C 事务计数（每一条真实的 i2c_master_* 调用算一次）。
 * 只读不改逻辑，方便在串口上核对"降频是否真的生效"。 */
static uint32_t s_txn_read;        /*!< 读事务累计 */
static uint32_t s_txn_write;       /*!< 写事务累计 */
static uint32_t s_txn_read_log;    /*!< 上一次汇总打印时的快照 */
static uint32_t s_txn_write_log;
static TickType_t s_txn_log_tick;  /*!< 上一次汇总打印的时刻 */

/* 一次事务结束后的记账 + 可选打印。 */
static void gt911_txn_account(bool is_write, uint16_t reg, esp_err_t ret)
{
    /* 三元表达式的结果是右值，不能直接 ++，先取指针再自增。 */
    uint32_t *counter = is_write ? &s_txn_write : &s_txn_read;
    const uint32_t n = ++(*counter);

#if GT911_LOG_EVERY_TXN
    /* 每次事务一行递增计数（排查用，移动时会刷屏）。 */
    ESP_LOGI(TAG, "[i2c] txn %s #%u reg=0x%04X %s", is_write ? "W" : "R", (unsigned)n,
             (unsigned)reg, esp_err_to_name(ret));
#else
    (void)ret;
    (void)reg;
#endif
    (void)n;
}

/* 周期汇总：一行说明这段窗口里 GT911 到底占了多少次 I2C。
 * 由 gt911_read_data() 每次进入时调用（它本来就被 LVGL 周期性调用）。 */
static void gt911_txn_log_periodic(void)
{
#if GT911_TXN_LOG_PERIOD_MS > 0
    const TickType_t now = xTaskGetTickCount();

    if (s_txn_log_tick == 0) {
        s_txn_log_tick = now;
        return;
    }
    if ((now - s_txn_log_tick) < pdMS_TO_TICKS(GT911_TXN_LOG_PERIOD_MS)) {
        return;
    }

    const uint32_t d_read = s_txn_read - s_txn_read_log;
    const uint32_t d_write = s_txn_write - s_txn_write_log;
    const uint32_t d_total = d_read + d_write;
    const uint32_t win_ms = (uint32_t)(now - s_txn_log_tick) * portTICK_PERIOD_MS;
    const uint32_t per_s = (win_ms > 0u) ? (d_total * 1000u / win_ms) : 0u;

    ESP_LOGI(TAG, "[i2c] txn %ums: read=%u write=%u total=%u (%u/s) | cum read=%u write=%u",
             (unsigned)win_ms, (unsigned)d_read, (unsigned)d_write, (unsigned)d_total,
             (unsigned)per_s, (unsigned)s_txn_read, (unsigned)s_txn_write);

    s_txn_read_log = s_txn_read;
    s_txn_write_log = s_txn_write;
    s_txn_log_tick = now;
#else
    /* 宏为 0：不打印，也不要在两端之间保留未用变量告警。 */
    s_txn_read_log = s_txn_read;
    s_txn_write_log = s_txn_write;
#endif
}

static esp_err_t gt911_i2c_read(gt911_driver_data_t *drv, uint16_t reg, uint8_t *data, size_t len)
{
    const uint8_t reg_bytes[2] = { (uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF) };

    const esp_err_t ret = i2c_master_transmit_receive(drv->dev, reg_bytes, sizeof(reg_bytes), data, len,
                                                      (int)drv->timeout_ms);
    gt911_txn_account(false, reg, ret);
    return ret;
}

static esp_err_t gt911_i2c_write(gt911_driver_data_t *drv, uint16_t reg, const uint8_t *data, size_t len)
{
    /* The register address plus the largest payload this driver sends: the 184-byte
     * panel config together with its checksum (0x80FF) and the refresh flag (0x8100),
     * i.e. 186 bytes, written in one transfer like the reference project does. */
    uint8_t buf[2 + GT911_CONFIG_LEN + 2];

    ESP_RETURN_ON_FALSE(len <= sizeof(buf) - 2, ESP_ERR_INVALID_SIZE, TAG,
                        "write of %u bytes exceeds the register write buffer", (unsigned)len);

    buf[0] = (uint8_t)(reg >> 8);
    buf[1] = (uint8_t)(reg & 0xFF);
    if (len > 0) {
        memcpy(&buf[2], data, len);
    }

    const esp_err_t ret = i2c_master_transmit(drv->dev, buf, len + 2, (int)drv->timeout_ms);
    gt911_txn_account(true, reg, ret);
    return ret;
}

/* --- Transfer wrappers (bus contention and failure accounting) -------------
 *
 * esp_driver_i2c reports the failure this board hits at run time as
 * ESP_ERR_TIMEOUT: when a transfer cannot even be started because another device
 * holds the shared bus longer than transaction_timeout_ms, the bus lock is taken
 * with that timeout and the call comes back with ESP_ERR_TIMEOUT and an error log
 * ("Failed to take bus lock, timeout"). The camera SCCB and the audio codec of
 * this board are on the same bus, so that happens every now and then.
 *
 * That error says nothing about the controller or its address, so it is absorbed
 * with one retry after a short back-off and is never counted as a controller
 * failure. Everything else (a NACK comes back as ESP_ERR_INVALID_RESPONSE, the
 * identity check as ESP_ERR_NOT_FOUND) is what a controller that lost its
 * address or a stuck bus looks like: those failures are counted, and
 * recover_after_failures of them in a row raise recover_requested, which the
 * next read picks up (see gt911_recover()). */
static void gt911_account(gt911_driver_data_t *drv, esp_err_t ret)
{
    if (ret == ESP_OK) {
        drv->fail_count = 0;
        drv->bus_busy_logged = false;
        return;
    }

    if (ret == ESP_ERR_TIMEOUT) {
        return;
    }

    if (drv->fail_count < 0xFF) {
        drv->fail_count++;
    }

    if (drv->fail_count == 1) {
        ESP_LOGW(TAG, "transfer failed (%s): counting, %u in a row trigger the recovery",
                 esp_err_to_name(ret), (unsigned)drv->recover_after_failures);
    } else {
        ESP_LOGD(TAG, "transfer failed (%s), %u in a row", esp_err_to_name(ret), (unsigned)drv->fail_count);
    }

    if (drv->recover_after_failures && drv->ready && drv->fail_count >= drv->recover_after_failures) {
        drv->recover_requested = true;
    }
}

/* A transfer failed: schedule a quiet window before the next check and print
 * at most one line per GT911_FAIL_LOG_INTERVAL_MS. The skip in gt911_read_data()
 * plus this rate limit keep a controller that stopped answering from flooding
 * the console and from re-entering the reset+probe recovery continuously. */
static void gt911_note_failure(gt911_driver_data_t *drv, esp_err_t ret, uint16_t reg)
{
    const TickType_t now = xTaskGetTickCount();
    uint32_t backoff = (drv->fail_backoff_ms == 0u)
                           ? GT911_FAIL_BACKOFF_INIT_MS
                           : drv->fail_backoff_ms * 2u;
    if (backoff > GT911_FAIL_BACKOFF_MAX_MS) {
        backoff = GT911_FAIL_BACKOFF_MAX_MS;
    }
    drv->fail_backoff_ms = backoff;
    drv->fail_backoff_until = now + pdMS_TO_TICKS(backoff);

    if (!drv->fail_logged ||
        (now - drv->fail_log_tick) >= pdMS_TO_TICKS(GT911_FAIL_LOG_INTERVAL_MS)) {
        ESP_LOGE(TAG, "read the report header (0x%04X) failed (%s): next check in %u ms",
                 (unsigned)reg, esp_err_to_name(ret), (unsigned)backoff);
        drv->fail_logged = true;
        drv->fail_log_tick = now;
    }
}

static void gt911_note_success(gt911_driver_data_t *drv)
{
    drv->fail_backoff_ms = 0u;
    drv->fail_backoff_until = 0;
    drv->fail_logged = false;
    drv->fail_log_tick = 0;
}

static esp_err_t gt911_read(gt911_driver_data_t *drv, uint16_t reg, uint8_t *data, size_t len)
{
    esp_err_t ret = gt911_i2c_read(drv, reg, data, len);

    for (int attempt = 0; attempt < GT911_BUS_BUSY_RETRIES && ret == ESP_ERR_TIMEOUT; attempt++) {
        if (!drv->bus_busy_logged) {
            ESP_LOGW(TAG, "the shared I2C bus was held for more than %u ms by another device "
                          "(camera SCCB / codec): retrying the transfer",
                     (unsigned)drv->timeout_ms);
            drv->bus_busy_logged = true;
        }
        vTaskDelay(pdMS_TO_TICKS(GT911_BUS_BUSY_BACKOFF_MS));
        ret = gt911_i2c_read(drv, reg, data, len);
    }

    gt911_account(drv, ret);
    return ret;
}

static esp_err_t gt911_write(gt911_driver_data_t *drv, uint16_t reg, const uint8_t *data, size_t len)
{
    esp_err_t ret = gt911_i2c_write(drv, reg, data, len);

    for (int attempt = 0; attempt < GT911_BUS_BUSY_RETRIES && ret == ESP_ERR_TIMEOUT; attempt++) {
        if (!drv->bus_busy_logged) {
            ESP_LOGW(TAG, "the shared I2C bus was held for more than %u ms by another device "
                          "(camera SCCB / codec): retrying the transfer",
                     (unsigned)drv->timeout_ms);
            drv->bus_busy_logged = true;
        }
        vTaskDelay(pdMS_TO_TICKS(GT911_BUS_BUSY_BACKOFF_MS));
        ret = gt911_i2c_write(drv, reg, data, len);
    }

    gt911_account(drv, ret);
    return ret;
}

/* GT9xx config checksum: the single-byte complement of the 184-byte sum. */
static uint8_t gt911_config_checksum(const uint8_t *cfg)
{
    uint8_t sum = 0;

    for (size_t i = 0; i < GT911_CONFIG_LEN; i++) {
        sum += cfg[i];
    }

    return (uint8_t)((~sum) + 1);
}

/* --- Bring-up steps of the reference driver (gt9xxx_init()) --------------- */

/* Read the IC version block and only accept a product id of the GT9xxx family
 * (the family shares this driver's register set; the reference driver accepts
 * exactly these ids as well). */
static esp_err_t gt911_read_product_id(gt911_driver_data_t *drv)
{
    uint8_t buf[GT911_PRODUCT_ID_LEN] = { 0 };
    uint8_t block_sum = 0;
    bool matched = false;

    ESP_RETURN_ON_ERROR(gt911_read(drv, GT911_PRODUCT_ID_REG, buf, sizeof(buf)), TAG,
                        "read the IC version block (0x%04X) failed", GT911_PRODUCT_ID_REG);

    for (size_t i = 0; i < sizeof(buf); i++) {
        block_sum = (uint8_t)(block_sum + buf[i]);
    }
    /* An all-zero block means the transfer was answered with nothing useful (the
     * bus is held, the address is latched differently, or the controller is not
     * out of its reset yet). */
    ESP_RETURN_ON_FALSE(block_sum, ESP_ERR_INVALID_CRC, TAG, "the IC version block is all zero");

    for (size_t i = 0; i < sizeof(gt911_product_ids) / sizeof(gt911_product_ids[0]); i++) {
        if (strncmp((const char *)buf, gt911_product_ids[i], 3) == 0) {
            matched = true;
            break;
        }
    }
    ESP_RETURN_ON_FALSE(matched, ESP_ERR_NOT_FOUND, TAG,
                        "this is not a GT9xxx controller: the IC version block answered "
                        "0x%02X 0x%02X 0x%02X 0x%02X 0x%02X", buf[0], buf[1], buf[2], buf[3], buf[4]);

    ESP_LOGI(TAG, "CTP ID:%c%c%c patch %02X%02X%02X mask %02X%02X%02X sensor 0x%02X",
             buf[0], buf[1], buf[2], buf[4], buf[5], buf[6], buf[7], buf[8], buf[9], buf[10]);

    return ESP_OK;
}

/* Software reset of the reference driver: 0x8040 = 0x02 asks the controller for a
 * reset, 0x8040 = 0 ends it. The ATK driver that is known to work on this panel
 * stops exactly here: it never writes 0x814E. */
static esp_err_t gt911_soft_reset(gt911_driver_data_t *drv)
{
    const uint8_t command_reset = GT911_COMMAND_SOFT_RESET;
    const uint8_t command_end = GT911_COMMAND_END_RESET;

    ESP_RETURN_ON_ERROR(gt911_write(drv, GT911_COMMAND_REG, &command_reset, 1), TAG,
                        "asking the controller for a soft reset failed");
    vTaskDelay(pdMS_TO_TICKS(GT911_SETTLE_MS));

    ESP_RETURN_ON_ERROR(gt911_write(drv, GT911_COMMAND_REG, &command_end, 1), TAG,
                        "ending the soft reset failed");
    vTaskDelay(pdMS_TO_TICKS(GT911_SETTLE_MS));

    return ESP_OK;
}

/* Read the 184-byte panel config in chunks (the size the reference driver uses). */
static esp_err_t gt911_read_config(gt911_driver_data_t *drv, uint8_t *cfg)
{
    size_t off = 0;

    while (off < GT911_CONFIG_LEN) {
        size_t left = GT911_CONFIG_LEN - off;
        uint8_t chunk = (uint8_t)(left > GT911_CONFIG_CHUNK_LEN ? GT911_CONFIG_CHUNK_LEN : left);

        ESP_RETURN_ON_ERROR(gt911_read(drv, (uint16_t)(GT911_CONFIG_REG + off), &cfg[off], chunk), TAG,
                            "read the panel config at 0x%04X failed", (unsigned)(GT911_CONFIG_REG + off));
        off += chunk;
    }

    return ESP_OK;
}

/* Step 3 of the bring-up comparison: the read-only build (step 2) showed what the
 * fault is. The panel config area (0x8047..0x80FE, checksum at 0x80FF) reads all
 * zeros on this module: version 0x00, range 0x0, checksum 0x00 - and the same read
 * 6 s into the run, so it is not a "read too early" artifact. The README of the
 * reference driver of this module states the two consequences of that:
 *   1) 芯片上电/复位后要从内部 NVM 加载出厂配置;读得太早(10 ms)时配置区读回 0;
 *   2) 配置区无效(ver=0 或校验和不匹配)时,I2C 一切正常但芯片不输出触摸坐标。
 * The module was measured with a valid factory table (ver=0x5C, 800x480, 5 points,
 * checksum 0xB4) though, so this panel's NVM has lost it - which is exactly
 * "I2C answers, polling runs, 0x814E stays 0x00 with a finger on the glass".
 *
 * The write is therefore enabled again, with the semantics of the reference
 * driver's gt9xxx_send_cfg(): the 184 bytes first, then {checksum, mode} to
 * 0x80FF/0x8100. The mode is what the first attempt got wrong: 0 = RAM only, which
 * was tried and changed nothing, 1 = the table is committed to the controller's
 * NVM as well, i.e. the panel gets its table back - including for other firmware
 * that never writes one (the ATK driver on this panel writes none either).
 *
 * See GT911触摸移植记录.md, "the controller never reports a point".
 *
 * Off again for the wiring check of the reworked module (TEMP WIRE): the write
 * was tried with mode 1 (i.e. committed to the NVM as well), the table read back
 * exactly as it was sent and the controller still reported no point - and the
 * next power-up read the area as zeros again, so nothing was kept. Writing the
 * NVM on every boot is not something to leave in while the hardware question of
 * this board is open.
 *
 * Step 7 (the run this is on now) turns the write back on, with the RAM mode and
 * with the watch window below: the table is sent as soon as the area reads
 * unusable, the controller is *not* reset after it, and the report header is then
 * polled every 50 ms for half a minute - the one state in which "can the engine
 * work off a table it got from the host" can be answered on its own. The
 * controller's NVM is never written from here any more (mode 1 was tried in step 5
 * and changed nothing, and it would overwrite a factory table that might still be
 * in there). */
/* TEMP DIAG (step 10, 2026-09-25): can this controller keep a table in its own
 * NVM at all? See temp_gt911_nvm_commit() below. It has to stay off while a round
 * looks at the RAM table of the normal bring-up: the experiment owns the config
 * area of the boot it runs in, so the RAM write is switched off together with it. */
#define TEMP_GT911_NVM_COMMIT       (0)
/* TEMP DIAG (step 11, 2026-09-26): the same panel touches on the ESP32-S3 board of
 * the acceptance project ("4.3寸RGB屏验收代码": gt9xxx.c drives touch RST through an
 * XL9555 expander and INT through GPIO40) and does not here, with its own NVM
 * table readable there (ver 0x5C, checksum 0xB4) and the config area of this board
 * reading zeros. So the fault is on this board's side of the reset/power path, and
 * the one state never looked at is "the controller is left completely alone".
 *
 * This round therefore does all three of them at once:
 *   1. no cold reset - whatever the controller loaded at its own power-on stays;
 *   2. no table write - the generic table must not overwrite that table (it never
 *      made the engine scan in steps 7/8/9 either);
 *   3. INT is not driven at all and RST only held at the inactive level, so a pad
 *      that floats on this board cannot hold the controller in reset.
 *
 * One boot now answers both open questions of step 10: what does the controller
 * load on this board after a real power-off, and does its engine scan with it. */
#define TEMP_GT911_SKIP_COLD_RESET  (0)   /* do the cold reset: it is what makes the controller load its own table (0xB4 came back in the NVM round) */
#define TEMP_GT911_NO_TABLE_WRITE   (1)
#define GT911_CONFIG_WRITE_ENABLED  (!TEMP_GT911_NVM_COMMIT && !TEMP_GT911_NO_TABLE_WRITE)
#define GT911_CONFIG_MODE_RAM       (0)   /* 0x8100 = 0: the table lives in RAM only */
#define GT911_CONFIG_MODE_NVM       (1)   /* 0x8100 = 1: the table is stored in the NVM too */
#define GT911_CONFIG_NVM_MS         (500) /* the flash write inside the controller takes longer */
#define GT911_CONFIG_SEND_MODE      (GT911_CONFIG_MODE_RAM)   /* keep the NVM out of it, see above */

/* TEMP DIAG (step 12, 2026-09-26): the module of this panel family ships two
 * 184-byte 800x480 tables with its own example code (the Wildfire STM32 project
 * inside "4.3寸RGB LCD 模块 资料下载" -> 1-电容触摸屏—触摸画板/User/touch/gt9xx.c,
 * one array with 0x3C and one with 0x3D as the seventh byte). Both spell 800x480
 * in bytes 1..4 exactly like the table the ATK board read out of this panel
 * (version 0x5C, checksum 0xB4), and neither has ever been tried on this board:
 * the only table tried so far is the generic ATK fallback (version 0x60,
 * checksum 0xC9), which this panel's engine ignores. Step 12 writes each
 * candidate into the RAM of the config area (mode 0, the controller's NVM stays
 * untouched), waits and polls 0x814E with a finger on the glass. */
/* THE GUIDE SAYS WHY NOTHING EVER WORKED (GT911 programming guide 4.4):
 * "对配置区（0x8047－0x80FE）任何寄存器修改时，需要更新 Config_Chksum（0x80FF），
 *  并在最后将 Config_Fresh (0x8100)写为 1，否则不生效" - the table only takes
 * effect with Config_Fresh = 1, and every candidate of step 12 was written with
 * Config_Fresh = 0 (GT911_CONFIG_MODE_RAM). Step 13 writes with mode 1, i.e.
 * Config_Fresh = 1, which also lets the controller keep the table in its NVM
 * according to the version rule of the same guide ("新下发的配置版本号大于原版本，
 * 或等于原版本号但配置内容有变化时保存"): the candidates are ordered by
 * increasing version so each one may still replace the previous.
 *
 * Only run this with the GT911 module in the socket: it writes the module's NVM. */
#define TEMP_GT911_TABLE_TRIAL      (0)   /* off: the round that runs now is the NVM commit */
#define TEMP_GT911_TRIAL_SECONDS    (12)   /* how long one candidate is watched */
#define TEMP_GT911_TRIAL_POLL_MS    (50)
#define TEMP_GT911_TRIAL_LOG_MS     (4000) /* heartbeat while a candidate reports nothing */

/* --- TEMP DIAG (step 5): does the controller accept a table at all? ---------
 *
 * Every boot of this board reads the whole panel config area as zeros - also the
 * one-shot read 6 s into the run, so the controller never brings up a table here
 * even though the same panel carried a valid factory one (ver 0x5C, checksum
 * 0xB4) under the reference driver of the module. A table that only sits in RAM
 * is lost at the next power-up, so the one thing left to try in software is to
 * hand the table over with the NVM flag set and then look at the area again after
 * a cold reset: only a copy the controller really kept can come back from that
 * reset. Sending a table is harmless here - the area holds nothing that a write
 * could overwrite (the 6 s reads prove it stays empty). Remove this together with
 * the rest of TEMP DIAG; the reference driver of the module deliberately uses
 * mode 0 only (its README: "mode 1 ... 可能永久改坏出厂配置"). */
#define TEMP_GT911_CONFIG_REPAIR    (0)

#if GT911_CONFIG_WRITE_ENABLED || TEMP_GT911_CONFIG_REPAIR || TEMP_GT911_NVM_COMMIT || TEMP_GT911_TABLE_TRIAL
/* Write a config table: the 184 bytes first, then {checksum, mode} as one two-byte
 * write to 0x80FF, i.e. the order of the reference driver. mode != 0 commits the
 * table to the controller's NVM, which takes longer than the RAM copy. */
static esp_err_t gt911_write_config(gt911_driver_data_t *drv, const uint8_t *cfg, uint8_t mode)
{
    /* The reference project of this panel ("1-电容触摸屏野火—触摸画板", GTP_Init_Panel())
     * writes the 184-byte table, its checksum (0x80FF) and the refresh flag (0x8100 = 1)
     * in ONE transfer of 186 bytes:
     *
     *   config[cfg_num + GTP_ADDR_LENGTH]     = (~check_sum) + 1;   // 0x80FF
     *   config[cfg_num + GTP_ADDR_LENGTH + 1] = 1;                  // 0x8100 refresh
     *   GTP_I2C_Write(GTP_ADDRESS, config, cfg_num + GTP_ADDR_LENGTH + 2);
     *
     * This driver used two separate transfers before; the single one is what the
     * panel is known to accept. */
    uint8_t frame[GT911_CONFIG_LEN + 2];

    memcpy(frame, cfg, GT911_CONFIG_LEN);
    frame[GT911_CONFIG_LEN] = gt911_config_checksum(cfg);      /* 0x80FF */
    frame[GT911_CONFIG_LEN + 1] = mode;                        /* 0x8100: refresh / save */

    ESP_RETURN_ON_ERROR(gt911_write(drv, GT911_CONFIG_REG, frame, sizeof(frame)), TAG,
                        "write the config table, its checksum and the refresh flag failed");
    /* The controller moves the table into its RAM (mode 0) or writes it to its NVM
     * (mode 1) - the reference driver waits 200 ms for the RAM case. */
    vTaskDelay(pdMS_TO_TICKS(mode ? GT911_CONFIG_NVM_MS : GT911_SETTLE_MS));

    return ESP_OK;
}

#endif /* GT911_CONFIG_WRITE_ENABLED || TEMP_GT911_CONFIG_REPAIR || TEMP_GT911_NVM_COMMIT */

/* Which table goes out: the generic fallback, or - when TEMP_GT911_USE_IMPORTED_TABLE
 * is set - the table dumped from the panel on the board where it touches (why,
 * see the comment of that array). The switch is a `const bool` and not a `#if` so
 * that the imported array stays referenced even while it is off: that is what
 * gen_golden_table.py --patch fills in, and an unreferenced one is dropped with
 * -Werror=unused-const-variable (which is why this selector is compiled in every
 * configuration, the read-only rounds of step 11 included: they name the table
 * they would have sent - see the #else branch of gt911_config_probe()). */
/* The 184-byte table the official project of this panel ships for a GT911
 * ("1-电容触摸屏野火—触摸画板", gt9xx.c, CTP_CFG_GT911): 800x480, 5 points, the 0x3D
 * variant. It is the only table of that project that is meant for a GT911 and it is
 * the one this driver now sends (and tries to store in the controller's NVM). */
static const uint8_t temp_gt911_official_table[GT911_CONFIG_LEN] = {
    0x00, 0x20, 0x03, 0xE0, 0x01, 0x05, 0x3D, 0x00, 0x01, 0x48,
    0x28, 0x0D, 0x50, 0x32, 0x03, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x18, 0x1A, 0x1E, 0x14, 0x8A, 0x2A, 0x0C,
    0x30, 0x38, 0x31, 0x0D, 0x00, 0x00, 0x02, 0xB9, 0x03, 0x2D,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x64, 0x32, 0x00, 0x00,
    0x00, 0x1D, 0x41, 0x94, 0xC5, 0x02, 0x07, 0x00, 0x00, 0x04,
    0xA5, 0x1F, 0x00, 0x94, 0x25, 0x00, 0x88, 0x2B, 0x00, 0x7D,
    0x33, 0x00, 0x74, 0x3C, 0x00, 0x74, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x18, 0x16, 0x14, 0x12, 0x10, 0x0E, 0x0C, 0x0A,
    0x08, 0x06, 0x04, 0x02, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x24, 0x22, 0x21, 0x20, 0x1F, 0x1E, 0x1D, 0x1C,
    0x18, 0x16, 0x13, 0x12, 0x10, 0x0F, 0x0A, 0x08, 0x06, 0x04,
    0x02, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
};

static const uint8_t *gt911_config_table(void)
{
    /* TEMP (2026-09-27): the table the official project of this panel sends for a
     * GT911 ("1-电容触摸屏野火—触摸画板", gt9xx.c, CTP_CFG_GT911): 800x480, 5 points,
     * the 0x3D variant. It replaces the generic fallback while the NVM commit of
     * this round runs; set TEMP_GT911_OFFICIAL_TABLE to 0 to go back to
     * "imported table or fallback". */
    if (TEMP_GT911_USE_IMPORTED_TABLE != 0) {
        return temp_gt911_imported_table;
    }

    return temp_gt911_official_table;
}

/* The X/Y output range sits at offsets 1..4 of the config table (little endian). */
static void gt911_config_geometry(const uint8_t *cfg, uint16_t *x_max, uint16_t *y_max)
{
    *x_max = (uint16_t)(cfg[1] | ((uint16_t)cfg[2] << 8));
    *y_max = (uint16_t)(cfg[3] | ((uint16_t)cfg[4] << 8));
}

/* --- TEMP (step 7/8): the watch windows that follow the table ----------------
 *
 * Every round before step 7 wrote the table and then reset the controller (or
 * reset it before reading the area), so the finger was never on the glass in the
 * state "table in the area, controller untouched since". Step 7 looked at that
 * state and the controller answered every poll (401 of 401) with 0 reports while
 * a finger was on the glass - and its log showed something new on the side: the
 * *software* reset keeps the config area (the probe that runs after it found the
 * table still there and did not write again), while the *cold* reset empties it
 * (it reloads nothing from the NVM of this controller, which is empty).
 *
 * Step 8 therefore watches the states one after the other, on a single boot:
 *   0. with the table the controller loaded from its own NVM after the cold reset
 *      (no write at all - that is how the ATK board's panel reads 0x5C/0xB4); if
 *      this window reports nothing, neither the table the panel was made with nor
 *      this controller detect a finger, which is the hardware verdict;
 *   1. right after the write - the state step 7 looked at, and
 *   2. right after the software reset that follows it - the state a controller
 *      without a table in its NVM has to be re-initialised in, with the table
 *      that came from the host still in the area (step 7's log showed that the
 *      software reset leaves the area of this controller alone).
 * Each window polls the report header every 50 ms and runs during the bring-up,
 * i.e. before LVGL, the codec and the camera exist, which is the quietest the
 * shared I2C bus ever gets - a timeout here is the controller.
 *
 * Take a finger off the screen and back on while a window runs (the log says when
 * each one starts). They are read only besides releasing the report header, which
 * is what the normal read path does too.
 *
 * Delete together with the rest of TEMP DIAG.
 * ------------------------------------------------------------------------- */
#define TEMP_GT911_TABLE_WATCH             (0)
#define TEMP_GT911_WATCH_NVM_TABLE         (1)     /* window 0: table came from the NVM */
#define TEMP_GT911_WATCH_NVM_SEC           (30)    /* how long window 0 runs */
#define TEMP_GT911_WATCH_SECONDS           (10)    /* window 1: right after the write */
#define TEMP_GT911_WATCH_AFTER_RESET       (0)     /* window 2: answered in step 9, off saves 20 s of boot */
#define TEMP_GT911_WATCH_AFTER_RESET_SEC   (20)    /* how long window 2 runs */
#define TEMP_GT911_WATCH_POLL_MS           (50)    /* one look at 0x814E every ... */
#define TEMP_GT911_WATCH_LOG_MS            (5000)  /* heartbeat while nothing arrives */

/* Defined below the pre-reset probe; called from the write path of
 * gt911_config_probe() and from the bring-up that follows it. */
#if TEMP_GT911_TABLE_WATCH
static void temp_gt911_table_watch(gt911_driver_data_t *drv, const char *when, uint32_t seconds);
#endif

#if TEMP_GT911_PRERESET_READ || TEMP_GT911_TABLE_WATCH || TEMP_GT911_NVM_COMMIT
/* Defined with the temporary probes below; the read-only path of gt911_config_probe()
 * dumps the whole 184-byte area with it. */
static void temp_gt911_hex(const uint8_t *data, size_t len, char *out);
#endif

/* Read-only look at the panel config area.
 *
 * The driver that is known to work on this panel (正点原子 ATK,
 * atk_rgblcd_touch_gtxx.c) never touches 0x8047..0x8100: it reads the PID, runs
 * the software reset and starts polling 0x814E. This driver used to read the
 * table and, when it looked unusable, write a fallback table into
 * 0x8047..0x8100 with save flag 0 - and from that build on the controller
 * stopped reporting touches (0x814E stays 0x00 while a finger is on the glass).
 * Writing into the config area is therefore out; what the ATK driver leaves in
 * is kept: a read, logged, plus the output range it carries when it looks usable.
 *
 * See GT911触摸移植记录.md, "the controller never reports a point".
 *
 * Returns true when this call wrote a table into the area: the bring-up uses
 * that to tell "the area was empty, the table came from here" (and the watch
 * window of the write path already ran) from "the area still held the table of
 * an earlier write, which is what the software reset leaves behind".
 */
static bool gt911_config_probe(gt911_driver_data_t *drv, const char *when)
{
    uint8_t cfg[GT911_CONFIG_LEN] = { 0 };
    uint8_t checksum = 0;
    uint8_t calculated = 0;
    uint16_t x_max = 0;
    uint16_t y_max = 0;

    if (gt911_read_config(drv, cfg) != ESP_OK) {
        ESP_LOGW(TAG, "reading the panel config (%s) failed", when);
        return false;
    }

    gt911_config_geometry(cfg, &x_max, &y_max);
    calculated = gt911_config_checksum(cfg);
    (void)gt911_read(drv, GT911_CONFIG_CHECKSUM_REG, &checksum, 1);

    ESP_LOGI(TAG, "panel config (%s): version 0x%02X, output range %ux%u, %u touch point(s), "
                  "checksum 0x%02X (calculated 0x%02X) - read only, nothing is written",
             when, cfg[0], x_max, y_max, cfg[5], checksum, calculated);

    if (cfg[0] != 0 && checksum == calculated && x_max > 0 && y_max > 0) {
        drv->panel_x_max = x_max;
        drv->panel_y_max = y_max;
        drv->geometry_valid = true;
        return false;
    }

    /* The area holds nothing usable. Drop whatever an earlier look of this run had
     * found: the caller must read the range of the look that came last and not a
     * stale one (this is what made the step 5 verdict of the bring-up comparison
     * claim the table had survived a reset, see GT911触摸移植记录.md §10.5). */
    drv->panel_x_max = 0;
    drv->panel_y_max = 0;
    drv->geometry_valid = false;

#if GT911_CONFIG_WRITE_ENABLED
    const uint8_t *table = gt911_config_table();

    ESP_LOGW(TAG, "the panel config the controller carries is not usable (version 0x%02X, checksum 0x%02X vs "
                  "0x%02X, range %ux%u): sending the %s table (version 0x%02X, checksum 0x%02X) with mode %u, "
                  "i.e. into the controller's RAM only - nothing is reset after it",
             cfg[0], checksum, calculated, x_max, y_max,
             (table == esp_lcd_touch_gt911_config_fallback) ? "fallback" : "imported",
             table[0], gt911_config_checksum(table), (unsigned)GT911_CONFIG_SEND_MODE);

    if (gt911_write_config(drv, table, GT911_CONFIG_SEND_MODE) != ESP_OK) {
        ESP_LOGW(TAG, "sending the panel config failed: the controller keeps the one it has");
        return false;
    }

#if TEMP_GT911_TABLE_WATCH
    /* Window 1 (see the macro above): the table is in the area and no reset has
     * followed it. */
    temp_gt911_table_watch(drv, "after the write, nothing reset since", TEMP_GT911_WATCH_SECONDS);
#endif

    memset(cfg, 0, sizeof(cfg));
    checksum = 0;
    if (gt911_read_config(drv, cfg) != ESP_OK) {
        ESP_LOGW(TAG, "reading the panel config back failed");
        return true;   /* the table went out, the area may hold it even if this read failed */
    }

    gt911_config_geometry(cfg, &x_max, &y_max);
    calculated = gt911_config_checksum(cfg);
    (void)gt911_read(drv, GT911_CONFIG_CHECKSUM_REG, &checksum, 1);
    ESP_LOGI(TAG, "panel config after the write: version 0x%02X, output range %ux%u, %u touch point(s), "
                  "checksum 0x%02X (calculated 0x%02X)",
             cfg[0], x_max, y_max, cfg[5], checksum, calculated);

    drv->panel_x_max = x_max;
    drv->panel_y_max = y_max;
    drv->geometry_valid = (x_max > 0 && y_max > 0 && checksum == calculated);

    return true;
#else
    /* Every boot so far read zeros here - right after the software reset the
     * controller answers this area with nothing useful - while the very same
     * panel touches fine with the ATK driver, which never looks at this area
     * either. So the read on its own says nothing about the panel, and nothing
     * is written into it. The output range then stays 0 (= "the controller
     * reported none") and the caller keeps its own 800x480. */
    ESP_LOGW(TAG, "the panel config the controller carries reads as unusable (version 0x%02X, checksum 0x%02X vs "
                  "0x%02X, range %ux%u): nothing is written into it, the controller works without a table",
             cfg[0], checksum, calculated, x_max, y_max);

    /* Step 11 (TEMP_GT911_NO_TABLE_WRITE): the table of this driver only gets a
     * name here, so that the round says out loud what it is *not* sending. */
    const uint8_t *would_send = gt911_config_table();

    ESP_LOGW(TAG, "TEMP NO-WRITE: nothing was sent, the %s table of this driver (version 0x%02X, checksum 0x%02X) "
                  "is the one steps 7/8/9 left in the area without the engine ever reporting a point",
             (would_send == esp_lcd_touch_gt911_config_fallback) ? "fallback" : "imported",
             would_send[0], gt911_config_checksum(would_send));

#if TEMP_GT911_PRERESET_READ || TEMP_GT911_TABLE_WATCH || TEMP_GT911_NVM_COMMIT
    /* Step 11: the whole 184 bytes, in four lines - if the controller brought a table
     * up on this board after a real power-off, this is where it lands. That table is
     * the one this panel's engine was made with, so it doubles as the golden table
     * the S3 board was supposed to be dumped for. */
    for (size_t off = 0; off < GT911_CONFIG_LEN; off += 46) {
        const size_t len = (GT911_CONFIG_LEN - off > 46) ? 46 : (GT911_CONFIG_LEN - off);
        char chunk[3 * 46 + 1];

        temp_gt911_hex(&cfg[off], len, chunk);
        ESP_LOGW(TAG, "TEMP NO-WRITE: 0x%04X (offset %u): %s",
                 (unsigned)(GT911_CONFIG_REG + off), (unsigned)off, chunk);
    }
#endif /* TEMP_GT911_PRERESET_READ || TEMP_GT911_TABLE_WATCH || TEMP_GT911_NVM_COMMIT */

    return false;
#endif
}

/* ---------------------------------------------------------------------------
 * TEMP PRE-RESET (step 6): what does the controller carry *before* this driver
 * resets it?
 *
 * Two different panels that both report touches on the ATK board read an all-zero
 * panel config area here, on every boot - while the table this driver writes can
 * be read back from that same area (so the reads are not the problem) and while
 * the reference driver on the ATK board reads a valid factory table there
 * (ver 0x5C, 800x480, 5 points, checksum 0xB4) after its own resets.
 *
 * The one moment never looked at is the state the controller is in as the board
 * comes up: it has been powered since power-on, so whatever its flash loaded into
 * the config area did so back then, and this driver has not touched RST or INT
 * yet. That is what this probe reads - read only, no pin is driven, both
 * addresses are looked at (the I2C address is the one the controller latched when
 * it powered up).
 *
 * Verdicts:
 *   - the area holds a table here but reads zeros after the reset of this driver
 *     -> the reset sequence of this driver is what empties it, and the reference
 *        sequence (gt9xxx_reset() of gt9xxx.c) is the one to copy exactly;
 *   - the area reads zeros here too
 *     -> the controller on this board never loads a table, and the table has to
 *        come from the host at every boot (what this driver does when
 *        GT911_CONFIG_WRITE_ENABLED is set).
 *
 * Delete together with the rest of TEMP DIAG.
 * ------------------------------------------------------------------------- */
#define TEMP_GT911_PRERESET_READ (0)

/* The watch window of step 7 (further down) formats its registers with the same
 * helper. */
#if TEMP_GT911_PRERESET_READ || TEMP_GT911_TABLE_WATCH || TEMP_GT911_NVM_COMMIT
/* "AA BB CC " into out, which needs 3 * len + 1 bytes. */
static void temp_gt911_hex(const uint8_t *data, size_t len, char *out)
{
    static const char digits[] = "0123456789ABCDEF";
    size_t at = 0;

    for (size_t i = 0; i < len; i++) {
        out[at++] = digits[data[i] >> 4];
        out[at++] = digits[data[i] & 0x0F];
        out[at++] = ' ';
    }

    out[at] = '\0';
}
#endif /* TEMP_GT911_PRERESET_READ || TEMP_GT911_TABLE_WATCH || TEMP_GT911_NVM_COMMIT */

#if TEMP_GT911_PRERESET_READ
/* One temporary device per address: the bus is owned by the caller and no device
 * of this driver exists yet at this point of the creation path. */
static void temp_gt911_prereset_read(gt911_driver_data_t *drv)
{
    const uint8_t addresses[2] = { drv->dev_addr, drv->alt_addr };
    uint8_t id_block[16] = { 0 };
    uint8_t cfg_block[32] = { 0 };
    /* Step 7: the three registers that make the two boards comparable line by
     * line - the command register, {checksum, save flag} and the report header. */
    uint8_t cmd_block[2] = { 0 };
    uint8_t state_block[4] = { 0 };
    uint8_t status_block[1] = { 0 };
    char cfg_hex[3 * sizeof(cfg_block) + 1];
    char id_hex[3 * sizeof(id_block) + 1];
    char cmd_hex[3 * sizeof(cmd_block) + 1];
    char state_hex[3 * sizeof(state_block) + 1];

    ESP_LOGW(TAG, "TEMP PRE-RESET: reading the panel config of both addresses before anything is reset "
                  "(the controller has been powered since power-on)");

    for (size_t i = 0; i < sizeof(addresses); i++) {
        const i2c_device_config_t device_config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addresses[i],
            .scl_speed_hz = drv->scl_speed_hz,
        };
        i2c_master_dev_handle_t dev = NULL;
        const uint8_t reg_addr[2] = { (uint8_t)(GT911_CONFIG_REG >> 8), (uint8_t)(GT911_CONFIG_REG & 0xFF) };
        esp_err_t ret;

        if (i2c_master_probe(drv->bus, addresses[i], (int)drv->timeout_ms) != ESP_OK) {
            ESP_LOGW(TAG, "TEMP PRE-RESET: 0x%02X is silent as the board came up", addresses[i]);
            continue;
        }

        if (i2c_master_bus_add_device(drv->bus, &device_config, &dev) != ESP_OK) {
            ESP_LOGW(TAG, "TEMP PRE-RESET: 0x%02X answered but no device for it could be added", addresses[i]);
            continue;
        }

        ret = i2c_master_transmit_receive(dev, reg_addr, sizeof(reg_addr), cfg_block, sizeof(cfg_block),
                                          (int)drv->timeout_ms);
        if (ret == ESP_OK) {
            const uint8_t id_reg_addr[2] = { (uint8_t)(GT911_PRODUCT_ID_REG >> 8),
                                             (uint8_t)(GT911_PRODUCT_ID_REG & 0xFF) };
            ret = i2c_master_transmit_receive(dev, id_reg_addr, sizeof(id_reg_addr), id_block, sizeof(id_block),
                                              (int)drv->timeout_ms);
        }

        if (ret == ESP_OK) {
            const uint16_t extra_regs[3] = { GT911_COMMAND_REG, GT911_CONFIG_CHECKSUM_REG, GT911_STATUS_REG };
            uint8_t *const extra_bufs[3] = { cmd_block, state_block, status_block };
            const size_t extra_lens[3] = { sizeof(cmd_block), sizeof(state_block), sizeof(status_block) };

            for (size_t r = 0; r < sizeof(extra_regs) / sizeof(extra_regs[0]); r++) {
                const uint8_t extra_addr[2] = { (uint8_t)(extra_regs[r] >> 8), (uint8_t)(extra_regs[r] & 0xFF) };

                (void)i2c_master_transmit_receive(dev, extra_addr, sizeof(extra_addr), extra_bufs[r],
                                                  extra_lens[r], (int)drv->timeout_ms);
            }
        }

        (void)i2c_master_bus_rm_device(dev);

        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "TEMP PRE-RESET: 0x%02X answered but the read failed (0x%X)", addresses[i], (int)ret);
            continue;
        }

        temp_gt911_hex(cfg_block, sizeof(cfg_block), cfg_hex);
        temp_gt911_hex(id_block, sizeof(id_block), id_hex);
        temp_gt911_hex(cmd_block, sizeof(cmd_block), cmd_hex);
        temp_gt911_hex(state_block, sizeof(state_block), state_hex);
        ESP_LOGW(TAG, "TEMP PRE-RESET: 0x%02X answered - config 0x%04X..+%u before any reset: %s(version 0x%02X)",
                 addresses[i], (unsigned)GT911_CONFIG_REG, (unsigned)sizeof(cfg_block), cfg_hex, cfg_block[0]);
        ESP_LOGW(TAG, "TEMP PRE-RESET: 0x%02X - id block 0x%04X..+%u before any reset: %s",
                 addresses[i], (unsigned)GT911_PRODUCT_ID_REG, (unsigned)sizeof(id_block), id_hex);
        ESP_LOGW(TAG, "TEMP PRE-RESET: 0x%02X - 0x%04X..+%u %s| 0x%04X..+%u %s(checksum 0x%02X, save flag 0x%02X), "
                      "0x%04X = 0x%02X before any reset",
                 addresses[i], (unsigned)GT911_COMMAND_REG, (unsigned)sizeof(cmd_block), cmd_hex,
                 (unsigned)GT911_CONFIG_CHECKSUM_REG, (unsigned)sizeof(state_block), state_hex,
                 state_block[0], state_block[1], (unsigned)GT911_STATUS_REG, status_block[0]);
    }
}
#endif /* TEMP_GT911_PRERESET_READ */

#if TEMP_GT911_TABLE_WATCH
/* Step 7 of the bring-up comparison (why, see the macro above the config probe):
 * the table has just been written into the config area and the controller was not
 * reset afterwards, so this window answers the one question no earlier round asked
 * - does the engine scan with a table that came from the host? */
static void temp_gt911_table_watch(gt911_driver_data_t *drv, const char *when, uint32_t seconds)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t deadline = start + pdMS_TO_TICKS(seconds * 1000);
    TickType_t next_idle = start + pdMS_TO_TICKS(TEMP_GT911_WATCH_LOG_MS);
    uint8_t cfg_head[8] = { 0 };
    uint8_t cfg_state[2] = { 0 };
    uint8_t cmd_block[2] = { 0 };
    char cfg_hex[3 * sizeof(cfg_head) + 1];
    uint8_t status = 0;
    uint32_t polls = 0;
    uint32_t reports = 0;
    uint32_t failed = 0;

    /* The table as the engine sees it right now, before the first poll - plus the
     * two registers the ATK dump prints, so the two boards can be diffed line by
     * line. */
    (void)gt911_read(drv, GT911_CONFIG_REG, cfg_head, sizeof(cfg_head));
    (void)gt911_read(drv, GT911_CONFIG_CHECKSUM_REG, cfg_state, sizeof(cfg_state));
    (void)gt911_read(drv, GT911_COMMAND_REG, cmd_block, sizeof(cmd_block));
    temp_gt911_hex(cfg_head, sizeof(cfg_head), cfg_hex);

    ESP_LOGW(TAG, "TEMP WATCH (%s): the table sits in the area as 0x%04X.. %s| checksum 0x%02X, save flag 0x%02X, "
                  "0x%04X = 0x%02X%02X",
             when, (unsigned)GT911_CONFIG_REG, cfg_hex, cfg_state[0], cfg_state[1],
             (unsigned)GT911_COMMAND_REG, cmd_block[0], cmd_block[1]);
    ESP_LOGW(TAG, "TEMP WATCH (%s): put a finger on the glass (and lift it again) during the next %u s: 0x%04X is "
                  "polled every %u ms",
             when, (unsigned)seconds, (unsigned)GT911_STATUS_REG, (unsigned)TEMP_GT911_WATCH_POLL_MS);

    while (xTaskGetTickCount() < deadline) {
        const uint8_t clear = 0;
        uint8_t points = 0;
        uint8_t buf[GT911_REPORT_BYTES(GT911_MAX_TOUCH_POINTS)] = { 0 };
        esp_err_t ret = gt911_read(drv, GT911_STATUS_REG, &status, sizeof(status));

        polls++;

        if (ret != ESP_OK) {
            failed++;
        } else if (status & GT911_STATUS_READY) {
            points = (uint8_t)(status & GT911_STATUS_COUNT_MASK);

            if (points > 0 && points <= GT911_MAX_TOUCH_POINTS &&
                gt911_read(drv, GT911_STATUS_REG, buf, GT911_REPORT_BYTES(points)) == ESP_OK) {
                const int int_level = (drv->int_gpio_num == GPIO_NUM_NC) ? -1 : gpio_get_level(drv->int_gpio_num);
                const uint16_t x = (uint16_t)(buf[1 + GT911_POINT_X_OFFSET] |
                                              ((uint16_t)buf[1 + GT911_POINT_X_OFFSET + 1] << 8));
                const uint16_t y = (uint16_t)(buf[1 + GT911_POINT_Y_OFFSET] |
                                              ((uint16_t)buf[1 + GT911_POINT_Y_OFFSET + 1] << 8));

                reports++;
                ESP_LOGW(TAG, "TEMP WATCH (%s): report %u: 0x814E = 0x%02X, %u point(s), point 1: x=%u y=%u, INT %d",
                         when, (unsigned)reports, status, points, x, y, int_level);
            }

            /* Release the header, exactly as the normal read path does. */
            (void)gt911_write(drv, GT911_STATUS_REG, &clear, sizeof(clear));
        }

        if (xTaskGetTickCount() >= next_idle) {
            const int int_level = (drv->int_gpio_num == GPIO_NUM_NC) ? -1 : gpio_get_level(drv->int_gpio_num);

            next_idle += pdMS_TO_TICKS(TEMP_GT911_WATCH_LOG_MS);
            ESP_LOGW(TAG, "TEMP WATCH (%s): 0x814E = 0x%02X, INT %d, %u poll(s), %u report(s), %u failed poll(s)",
                     when, status, int_level, (unsigned)polls, (unsigned)reports, (unsigned)failed);
        }

        vTaskDelay(pdMS_TO_TICKS(TEMP_GT911_WATCH_POLL_MS));
    }

    ESP_LOGW(TAG, "TEMP WATCH VERDICT (%s): %u poll(s), %u report(s), %u failed poll(s) in %u s - %s",
             when, (unsigned)polls, (unsigned)reports, (unsigned)failed, (unsigned)seconds,
             reports ? "the engine scans and reports as soon as it has a table from the host, so the empty area "
                       "was the whole fault"
                     : "the engine reports nothing even with a table in the area and nothing resetting it, so "
                       "this table (or this controller) is not what this panel needs");
}
#endif /* TEMP_GT911_TABLE_WATCH */

#if TEMP_GT911_TABLE_TRIAL
/* The two tables of the module's own example code (why, see the macro above),
 * verbatim, 184 bytes each: byte 0 is the config version, bytes 1..4 the output
 * range in little endian, byte 5 the number of touch points. */
static const uint8_t temp_gt911_vendor_a[GT911_CONFIG_LEN] = {
    0x00, 0x20, 0x03, 0xE0, 0x01, 0x05, 0x3C, 0x00, 0x01, 0x08,
    0x28, 0x0C, 0x50, 0x32, 0x03, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x17, 0x19, 0x1E, 0x14, 0x8B, 0x2B, 0x0D,
    0x33, 0x35, 0x0C, 0x08, 0x00, 0x00, 0x00, 0x9A, 0x03, 0x11,
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x32, 0x00, 0x00,
    0x00, 0x20, 0x58, 0x94, 0xC5, 0x02, 0x00, 0x00, 0x00, 0x04,
    0xB0, 0x23, 0x00, 0x93, 0x2B, 0x00, 0x7B, 0x35, 0x00, 0x69,
    0x41, 0x00, 0x5B, 0x4F, 0x00, 0x5B, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x02, 0x04, 0x06, 0x08, 0x0A, 0x0C, 0x0E, 0x10,
    0x12, 0x14, 0x16, 0x18, 0x1A, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x02, 0x04, 0x06, 0x08, 0x0A, 0x0C, 0x0F,
    0x10, 0x12, 0x13, 0x16, 0x18, 0x1C, 0x1D, 0x1E, 0x1F, 0x20,
    0x21, 0x22, 0x24, 0x26, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00,
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF,
};

static const uint8_t temp_gt911_vendor_b[GT911_CONFIG_LEN] = {
    0x00, 0x20, 0x03, 0xE0, 0x01, 0x05, 0x3D, 0x00, 0x01, 0x48,
    0x28, 0x0D, 0x50, 0x32, 0x03, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x18, 0x1A, 0x1E, 0x14, 0x8A, 0x2A, 0x0C,
    0x30, 0x38, 0x31, 0x0D, 0x00, 0x00, 0x02, 0xB9, 0x03, 0x2D,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x64, 0x32, 0x00, 0x00,
    0x00, 0x1D, 0x41, 0x94, 0xC5, 0x02, 0x07, 0x00, 0x00, 0x04,
    0xA5, 0x1F, 0x00, 0x94, 0x25, 0x00, 0x88, 0x2B, 0x00, 0x7D,
    0x33, 0x00, 0x74, 0x3C, 0x00, 0x74, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x18, 0x16, 0x14, 0x12, 0x10, 0x0E, 0x0C, 0x0A,
    0x08, 0x06, 0x04, 0x02, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x24, 0x22, 0x21, 0x20, 0x1F, 0x1E, 0x1D, 0x1C,
    0x18, 0x16, 0x13, 0x12, 0x10, 0x0F, 0x0A, 0x08, 0x06, 0x04,
    0x02, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
};

/* The 184 bytes the GT1151Q module that touches on this board carries in its own
 * config area (read with TEMP_GT911_PRERESET_READ / TEMP NO-WRITE on 2026-09-26,
 * version 0x5C, 800x480, 5 points). Same module family, so it is the closest
 * thing to a factory table of the GT911 module that is available on this machine
 * without moving the panel back to the board it still touches on. */
static const uint8_t temp_gt911_gt1151_factory[GT911_CONFIG_LEN] = {
    0x5C, 0x20, 0x03, 0xE0, 0x01, 0x05, 0x3D, 0x00, 0x00, 0x82,
    0x20, 0x03, 0xE0, 0x01, 0x05, 0x35, 0x14, 0x00, 0x00, 0x02,
    0x0C, 0x5F, 0x4B, 0x35, 0x01, 0x00, 0x06, 0x06, 0x1E, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x64,
    0x08, 0x32, 0x28, 0x28, 0x64, 0x00,
    0x00, 0x87, 0xA0, 0xCD, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x00, 0x13,
    0x74, 0x76, 0xEB, 0x06, 0x00, 0x1D, 0x52, 0x24, 0xFA, 0x1E,
    0x18, 0x32, 0xAA, 0x63, 0x99, 0x6E, 0x82, 0x79, 0x80, 0x85,
    0x00, 0x00, 0x00, 0x00, 0x64, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x58, 0x9C, 0xC0, 0x94, 0x85, 0x28, 0x0A, 0x03, 0xAA,
    0x63, 0x99, 0x6E, 0x8A, 0x79, 0x80, 0x85, 0x77, 0x90, 0x71,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0A, 0x0B, 0x0C, 0x0D,
    0x0E, 0x0F, 0x10, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
    0x19, 0x1A, 0x1B, 0x1D, 0x1F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

/* Watch 0x814E while one candidate sits in the area: reports can only come from
 * the engine scanning this table. Everything read or cleared here is what the
 * normal read path touches as well. */
static uint32_t temp_gt911_trial_watch(gt911_driver_data_t *drv, const char *name, uint32_t seconds)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t deadline = start + pdMS_TO_TICKS(seconds * 1000);
    TickType_t next_idle = start + pdMS_TO_TICKS(TEMP_GT911_TRIAL_LOG_MS);
    uint8_t cfg_head[8] = { 0 };
    uint8_t status = 0;
    char cfg_hex[3 * sizeof(cfg_head) + 1];
    uint32_t polls = 0;
    uint32_t reports = 0;
    uint32_t failed = 0;

    (void)gt911_read(drv, GT911_CONFIG_REG, cfg_head, sizeof(cfg_head));
    temp_gt911_hex(cfg_head, sizeof(cfg_head), cfg_hex);
    ESP_LOGW(TAG, "TEMP TRIAL (%s): the candidate sits in 0x%04X.. as %s| finger on the glass for %u s",
             name, (unsigned)GT911_CONFIG_REG, cfg_hex, (unsigned)seconds);

    while (xTaskGetTickCount() < deadline) {
        const uint8_t clear = 0;
        uint8_t points = 0;
        uint8_t buf[GT911_REPORT_BYTES(GT911_MAX_TOUCH_POINTS)] = { 0 };
        const esp_err_t ret = gt911_read(drv, GT911_STATUS_REG, &status, sizeof(status));

        polls++;

        if (ret != ESP_OK) {
            failed++;
        } else if (status & GT911_STATUS_READY) {
            points = (uint8_t)(status & GT911_STATUS_COUNT_MASK);

            if (points > 0 && points <= GT911_MAX_TOUCH_POINTS &&
                gt911_read(drv, GT911_STATUS_REG, buf, GT911_REPORT_BYTES(points)) == ESP_OK) {
                const uint16_t x = (uint16_t)(buf[1 + GT911_POINT_X_OFFSET] |
                                              ((uint16_t)buf[1 + GT911_POINT_X_OFFSET + 1] << 8));
                const uint16_t y = (uint16_t)(buf[1 + GT911_POINT_Y_OFFSET] |
                                              ((uint16_t)buf[1 + GT911_POINT_Y_OFFSET + 1] << 8));

                reports++;
                ESP_LOGW(TAG, "TEMP TRIAL (%s): report %u: 0x814E = 0x%02X, %u point(s), point 1: x=%u y=%u",
                         name, (unsigned)reports, status, points, x, y);
            }

            (void)gt911_write(drv, GT911_STATUS_REG, &clear, sizeof(clear));
        }

        if (xTaskGetTickCount() >= next_idle) {
            next_idle += pdMS_TO_TICKS(TEMP_GT911_TRIAL_LOG_MS);
            ESP_LOGW(TAG, "TEMP TRIAL (%s): 0x814E = 0x%02X, %u poll(s), %u report(s), %u failed poll(s)",
                     name, status, (unsigned)polls, (unsigned)reports, (unsigned)failed);
        }

        vTaskDelay(pdMS_TO_TICKS(TEMP_GT911_TRIAL_POLL_MS));
    }

    ESP_LOGW(TAG, "TEMP TRIAL VERDICT (%s): %u poll(s), %u report(s), %u failed poll(s) in %u s - %s",
             name, (unsigned)polls, (unsigned)reports, (unsigned)failed, (unsigned)seconds,
             reports ? "THIS TABLE WORKS - the engine scans with it"
                     : "no report with this candidate");

    return reports;
}

/* Step 12: try the candidates one after the other. The first one the engine
 * reports a point with is the table this panel wants, and the log names it. */
static void temp_gt911_table_trial(gt911_driver_data_t *drv)
{
    uint8_t id_block[4] = { 0 };
    uint8_t with_version[GT911_CONFIG_LEN];
    const struct {
        const char *name;
        const uint8_t *table;
        uint8_t version;      /* 0: as the example ships it, otherwise the version byte to force */
    } candidates[] = {
        /* The table the official project of this panel sends for a GT911, first. */
        { "OFFICIAL GT911 table (800x480, 5 points, as the reference project ships it)", temp_gt911_vendor_b, 0 },
        { "official table of the 0x3C variant", temp_gt911_vendor_a, 0 },
        { "GT1151Q module factory table (version 0x5C)", temp_gt911_gt1151_factory, 0 },
        { "OFFICIAL GT911 table with version 0x5D", temp_gt911_vendor_b, 0x5D },
        { "0x3C variant with version 0x5E", temp_gt911_vendor_a, 0x5E },
    };
    const char *winner = NULL;

    /* Safety catch: this round writes with Config_Fresh = 1, so the controller may
     * keep the table in its NVM. Only the module that needs a table may be in the
     * socket - the GT1151Q module of this board carries a working factory table
     * that must not be overwritten. */
    if (gt911_read(drv, GT911_PRODUCT_ID_REG, id_block, sizeof(id_block)) != ESP_OK ||
        memcmp(id_block, "911", 3) != 0) {
        ESP_LOGW(TAG, "TEMP TRIAL: the controller reports '%c%c%c' and not '911', so the trial is skipped - "
                      "it writes Config_Fresh and would touch the NVM of the module in the socket",
                 id_block[0], id_block[1], id_block[2]);
        return;
    }

    ESP_LOGW(TAG, "TEMP TRIAL: %u candidate table(s), %u s each, each written with Config_Fresh = 1 (without it "
                  "the guide says the table does not take effect at all) - keep a finger on the glass and slide "
                  "it around while they run",
             (unsigned)(sizeof(candidates) / sizeof(candidates[0])), (unsigned)TEMP_GT911_TRIAL_SECONDS);

    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        const uint8_t *table = candidates[i].table;

        if (candidates[i].version != 0) {
            memcpy(with_version, table, sizeof(with_version));
            with_version[0] = candidates[i].version;
            table = with_version;
        }

        /* Config_Fresh = 1: the table has to be marked fresh or the controller
         * ignores it, and with it the controller may keep the table in its NVM. */
        if (gt911_write_config(drv, table, GT911_CONFIG_MODE_NVM) != ESP_OK) {
            ESP_LOGE(TAG, "TEMP TRIAL (%s): the write failed, skipping this candidate", candidates[i].name);
            continue;
        }

        if (temp_gt911_trial_watch(drv, candidates[i].name, TEMP_GT911_TRIAL_SECONDS) > 0) {
            winner = candidates[i].name;
        }
    }

    ESP_LOGW(TAG, "TEMP TRIAL SUMMARY: %s",
             winner ? winner : "none of the candidates made the engine report a point");
}
#endif /* TEMP_GT911_TABLE_TRIAL */

#if TEMP_GT911_CONFIG_REPAIR || TEMP_GT911_NVM_COMMIT
/* Defined further down, next to the creation path that calls it. Step 10: the
 * NVM commit test calls it too, so the declaration has to be compiled whenever
 * either switch is on (with only TEMP_GT911_NVM_COMMIT on this was an implicit
 * declaration, which newer compilers reject). */
static esp_err_t gt911_hw_reset(gt911_driver_data_t *drv);

/* Step 5 of the bring-up comparison (why, see the macro above): send the table
 * with the NVM flag and then find out whether the controller kept it - the cold
 * reset in the middle is what makes the difference between "the table is still
 * there because the controller stored it" and "the table is only in RAM". Read
 * only besides that one write, and it runs once, at creation. */
static void temp_gt911_config_repair(gt911_driver_data_t *drv)
{
    ESP_LOGW(TAG, "TEMP REPAIR: the panel config area of this controller holds nothing, so this module's "
                  "184-byte 800x480 table is sent with mode %u (the controller is asked to keep it in its NVM)",
             (unsigned)GT911_CONFIG_MODE_NVM);

    if (gt911_write_config(drv, esp_lcd_touch_gt911_config_fallback, GT911_CONFIG_MODE_NVM) != ESP_OK) {
        ESP_LOGE(TAG, "TEMP REPAIR: sending the table failed, the controller keeps what it has - no verdict");
        return;
    }

    gt911_config_probe(drv, "right after the table was sent (still the same power-up)");

    if (gt911_hw_reset(drv) != ESP_OK) {
        ESP_LOGE(TAG, "TEMP REPAIR: the cold reset that follows the table failed - no verdict");
        return;
    }

    /* Only the NVM copy of the table can come back from this reset (see the
     * comment of the macro: the area was empty on every boot before). */
    gt911_config_probe(drv, "after the cold reset that followed the table");

    if (drv->geometry_valid) {
        ESP_LOGW(TAG, "TEMP REPAIR VERDICT: the table came back after the cold reset, so the controller kept it "
                      "in its NVM - the storage path works and this panel now carries the table; if a point still "
                      "does not appear, what this panel rejects is the table itself");
    } else {
        ESP_LOGW(TAG, "TEMP REPAIR VERDICT: the area reads empty again after the cold reset and the controller "
                      "has not answered a reset with a table of its own either, so it did not keep the table: the "
                      "storage path is closed and the table has to come from the host at every boot");
    }
}
#endif /* TEMP_GT911_CONFIG_REPAIR */

#if TEMP_GT911_NVM_COMMIT
/* Step 10 of the bring-up comparison (2026-09-25): the one question the nine rounds
 * before this one left open.
 *
 * All of them asked whether a table the *host* puts into the config area makes the
 * engine scan, and all of them answered no (steps 7/8/9: 600/400/400 polls, 0
 * reports, a finger on the glass). What was never asked is whether this controller
 * can hold a table of its own, although that is the only form an engine which comes
 * up with a cold reset can ever see: the cold reset reloads the area from the NVM
 * (step 9, F2 - the host copy in RAM is gone after it) and the NVM of this
 * controller reads empty (version 0x00, checksum 0x00).
 *
 * This asks it in the quietest part of the boot (before LVGL, the codec and the
 * camera exist) and in the order of the reference driver's gt9xxx_send_cfg():
 *
 *   1. write the 184 bytes, then {checksum, 1} - mode 1 is the "keep it" form,
 *   2. watch 0x80FF/0x8100 while the flash write runs: the save flag has to fall
 *      back to 0, which is how the controller says "stored",
 *   3. cold reset - the one reset that reloads the config area from the NVM,
 *   4. read the area again: only a copy the controller really stored comes back.
 *
 * Verdicts: a table that came back means the restore path exists (import the table
 * of this panel into temp_gt911_imported_table and have it stored once); a table
 * that did not come back means the NVM of this module is closed, and only a table
 * its engine accepts *in RAM* would help - every round so far failed at that.
 *
 * Delete together with the rest of TEMP DIAG. */
static void temp_gt911_nvm_commit(gt911_driver_data_t *drv)
{
    const uint8_t *table = gt911_config_table();
    uint8_t area[32] = { 0 };
    uint8_t state[2] = { 0 };
    char hex[3 * sizeof(area) + 1];
    bool save_cleared = false;

    ESP_LOGW(TAG, "TEMP NVM: asking the controller to keep this module's table (version 0x%02X, checksum 0x%02X) "
                  "in its own NVM - mode 1 of the reference driver's gt9xxx_send_cfg()",
             table[0], gt911_config_checksum(table));

    if (gt911_read(drv, GT911_CONFIG_CHECKSUM_REG, state, sizeof(state)) == ESP_OK) {
        ESP_LOGW(TAG, "TEMP NVM: before the write 0x80FF = 0x%02X, 0x8100 (save flag) = 0x%02X",
                 state[0], state[1]);
    }

    if (gt911_write_config(drv, table, GT911_CONFIG_MODE_NVM) != ESP_OK) {
        ESP_LOGE(TAG, "TEMP NVM: the write itself failed - no verdict");
        return;
    }

    for (int i = 0; i < 20; i++) {
        if (gt911_read(drv, GT911_CONFIG_CHECKSUM_REG, state, sizeof(state)) == ESP_OK) {
            ESP_LOGI(TAG, "TEMP NVM: +%d ms after the write 0x80FF = 0x%02X, 0x8100 = 0x%02X",
                     (i + 1) * 100, state[0], state[1]);
            if (state[1] == 0) {
                save_cleared = true;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (gt911_read(drv, GT911_CONFIG_REG, area, sizeof(area)) == ESP_OK) {
        temp_gt911_hex(area, sizeof(area), hex);
        ESP_LOGW(TAG, "TEMP NVM: the area after the write: %s(version 0x%02X)", hex, area[0]);
    }

    if (gt911_hw_reset(drv) != ESP_OK) {
        ESP_LOGE(TAG, "TEMP NVM: the cold reset that should reload the area failed - no verdict");
        return;
    }

    memset(area, 0, sizeof(area));
    if (gt911_read(drv, GT911_CONFIG_REG, area, sizeof(area)) != ESP_OK) {
        ESP_LOGE(TAG, "TEMP NVM: reading the area after the cold reset failed - no verdict");
        return;
    }

    temp_gt911_hex(area, sizeof(area), hex);
    ESP_LOGW(TAG, "TEMP NVM: the area after the cold reset: %s(version 0x%02X)%s", hex, area[0],
             save_cleared ? "" : ", the save flag never fell back to 0");

    if (area[0] != 0) {
        ESP_LOGW(TAG, "TEMP NVM VERDICT: the table came back from the cold reset, so the controller kept it in "
                      "its NVM - the restore path works: import the table of this panel (see "
                      "TEMP_GT911_USE_IMPORTED_TABLE) and have it stored once, a blank module is repairable");
    } else {
        ESP_LOGE(TAG, "TEMP NVM VERDICT: nothing came back from the cold reset%s, so this controller holds no "
                      "table of its own - the NVM path is closed and only a table its engine accepts in RAM "
                      "would help (every earlier round failed at that, so the module has to be replaced or its "
                      "own table recovered first)",
                 save_cleared ? " although the save flag had fallen back to 0" : "");
    }
}
#endif /* TEMP_GT911_NVM_COMMIT */

#if TEMP_GT911_SKIP_COLD_RESET
/* Step 11 (see TEMP_GT911_SKIP_COLD_RESET): do not reset the controller and do not
 * drive INT either. Driving INT to the strap level only makes sense while RST is
 * being pulsed - with RST left alone the controller latched its address itself at
 * power-on and a driven INT would fight its interrupt output, so INT is handed
 * back as the floating input it is in normal operation and the caller probes both
 * addresses. RST is only held at the inactive level: after the reset of the ESP32
 * that pad would float on this board, and a controller that reads a floating RST
 * as asserted never finishes loading its own table. */
static void temp_gt911_hands_off(gt911_driver_data_t *drv)
{
    const gpio_config_t rst_high = {
        .pin_bit_mask = BIT64(drv->rst_gpio_num),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    (void)gpio_reset_pin(drv->rst_gpio_num);
    (void)gpio_config(&rst_high);
    (void)gpio_set_level(drv->rst_gpio_num, 1);

    (void)gpio_reset_pin(drv->int_gpio_num);
    (void)gpio_set_direction(drv->int_gpio_num, GPIO_MODE_INPUT);
    (void)gpio_set_pull_mode(drv->int_gpio_num, GPIO_FLOATING);

    ESP_LOGW(TAG, "TEMP HANDS-OFF: RST GPIO%d held at 1, INT GPIO%d left as a floating input (reads %d), no "
                  "reset and no table write in this boot - the controller keeps whatever it loaded at power-on",
             (int)drv->rst_gpio_num, (int)drv->int_gpio_num, gpio_get_level(drv->int_gpio_num));
}
#endif /* TEMP_GT911_SKIP_COLD_RESET */

/* The bring-up of gt9xxx_init() once the controller answers on the bus: product
 * id, software reset and a read-only look at the panel config. Shared by the
 * creation and the recovery. */
static esp_err_t gt911_bringup(gt911_driver_data_t *drv)
{
    ESP_RETURN_ON_ERROR(gt911_read_product_id(drv), TAG, "reading the product id failed");
    /* TEMP DIAG (step 4): this board reads the panel config area as zeros on every
     * boot, while the reference driver of the module found a valid factory table
     * there (ver 0x5C, 800x480, 5 points, checksum 0xB4) on this very panel. Both
     * bring-ups do the same two steps in the same order - the cold reset of the
     * BSP, then the software reset of the reference driver - so read the area on
     * both sides of the software reset: whichever side reads zeros is the step
     * that empties it. Read only, remove together with the rest of TEMP DIAG. */
    const bool written_before_soft_reset = gt911_config_probe(drv, "after the cold reset, before the software reset");
#if TEMP_GT911_TABLE_WATCH && TEMP_GT911_WATCH_NVM_TABLE
    /* Window 0 (step 9, see the macro above): the area came out of the cold reset
     * with a table this driver did not write, i.e. the controller loaded it from
     * its own NVM - that is the state the ATK board's panel is in (ver 0x5C,
     * checksum 0xB4). Nothing has touched the controller since that reset, so a
     * finger on the glass here is the cleanest test of the panel itself: if this
     * window stays at 0 reports, not even the table the panel was made with makes
     * this controller report a point. */
    if (!written_before_soft_reset && drv->geometry_valid) {
        temp_gt911_table_watch(drv, "with the table the controller loaded from its own NVM",
                               TEMP_GT911_WATCH_NVM_SEC);
    }
#endif
    ESP_RETURN_ON_ERROR(gt911_soft_reset(drv), TAG, "the software reset failed");
#if TEMP_GT911_TABLE_WATCH && TEMP_GT911_WATCH_AFTER_RESET
    const bool written_after_soft_reset = gt911_config_probe(drv, "after the software reset");
#else
    /* The probe is the read-only look at the area after the software reset; only
     * window 2 uses its return value, so it stays a plain call here. */
    (void)gt911_config_probe(drv, "after the software reset");
#endif
#if TEMP_GT911_TABLE_WATCH && TEMP_GT911_WATCH_AFTER_RESET
    /* Window 2 (step 8, see the macro above): the software reset is the one reset
     * that leaves the area of this controller alone (the probe above did not have
     * to write anything when it says the table is still there), so this is the
     * state a controller without a table in its NVM has to be brought up in - and
     * the window in which nothing else has touched the controller since. It is
     * only looked at when the table really survived: when the probe had to write
     * it again, its own window 1 already covered that state. */
    if (!written_after_soft_reset && drv->geometry_valid) {
        temp_gt911_table_watch(drv, "after the software reset that followed the write",
                               TEMP_GT911_WATCH_AFTER_RESET_SEC);
    } else if (written_after_soft_reset) {
        ESP_LOGW(TAG, "TEMP WATCH: the software reset emptied the area, so the table came from the host again "
                      "(window 1 above) and there is no window 2 to run for this state");
    }
#endif
#if TEMP_GT911_CONFIG_REPAIR
    /* Only when the area really holds nothing: this is the attempt to let the
     * controller store the table itself (see the macro above for why). */
    if (!drv->geometry_valid) {
        temp_gt911_config_repair(drv);
    }
#endif
#if TEMP_GT911_TABLE_TRIAL
    /* Step 12: the candidate tables of the module's own example code. It owns the
     * config area from here on, so it runs last. */
    temp_gt911_table_trial(drv);
#endif

    return ESP_OK;
}

/* --- Read path (the flow of gt9xxx_scan()) ------------------------------- */

/* Read one report. 0x814E bit7 says a report is waiting and the point blocks stay
 * stable until that flag is written back to 0, so the header and the points are
 * fetched in one transfer and the flag is released right after it. Nothing is
 * checksum-verified: a GT911 report ends with the last point's reserved byte. */
/* Publish a point count without touching the coordinates: the caller reads the
 * coordinates for the count it gets back here. */
static void gt911_publish_points(esp_lcd_touch_handle_t tp, uint8_t points)
{
    portENTER_CRITICAL(&tp->data.lock);
    tp->data.points = points;
    portEXIT_CRITICAL(&tp->data.lock);
}

/* ---------------------------------------------------------------------------
 * TEMP DIAG (step 1): does the controller report points at all?
 *
 * The shipped build cannot answer that: every line of the success path below is
 * an ESP_LOGD and CONFIG_LOG_MAXIMUM_LEVEL = 3 compiles those out, so a silent
 * log means "there was nothing to print", not "nothing arrived". This helper
 * reports the raw report header (0x814E) at INFO level instead: whenever it
 * changes, once per second while it stays the same, and rate limited while
 * points arrive, so a held finger does not flood the console.
 *
 * Delete this block (the two defines, the helper, the four diag fields of
 * gt911_driver_data_t and the -- TEMP DIAG -- calls below) once the question is
 * answered.
 * ------------------------------------------------------------------------- */
/* Master switch of the whole TEMP DIAG block.
 * 0 = no 0x814E heartbeat and no one-shot config re-read on the console.
 * 1 = bring both back while debugging the touch controller (the struct fields,
 *     the poll counter and the call sites are kept in place either way). */
#define TEMP_GT911_DIAG_ENABLED    (0)

#define TEMP_GT911_DIAG_IDLE_MS    (1000)  /* heartbeat while it keeps saying "no report" */
#define TEMP_GT911_DIAG_REPORT_MS  (200)   /* rate limit while reports arrive */
#define TEMP_GT911_DIAG_CONFIG_MS  (5000)  /* one read-only look at the config area, step 2 */

static void temp_gt911_diag(gt911_driver_data_t *drv, uint8_t status, uint8_t points,
                            const uint16_t first_point[3])
{
#if TEMP_GT911_DIAG_ENABLED
    const TickType_t now = xTaskGetTickCount();
    const TickType_t interval = pdMS_TO_TICKS((points > 0) ? TEMP_GT911_DIAG_REPORT_MS
                                                          : TEMP_GT911_DIAG_IDLE_MS);
    const uint32_t polls = drv->diag_polls_since_log;

    if (drv->diag_logged && status == drv->diag_status && (now - drv->diag_tick) < interval) {
        return;
    }

    drv->diag_tick = now;
    drv->diag_status = status;
    drv->diag_polls_since_log = 0;
    drv->diag_logged = true;

    const int int_level = (drv->int_gpio_num == GPIO_NUM_NC) ? -1 : gpio_get_level(drv->int_gpio_num);

    if (points > 0 && first_point != NULL) {
        ESP_LOGI(TAG, "TEMP DIAG: 0x814E = 0x%02X, %u point(s), point 1: x=%u y=%u size=%u, INT %d",
                 status, points, first_point[0], first_point[1], first_point[2], int_level);
    } else {
        ESP_LOGI(TAG, "TEMP DIAG: 0x814E = 0x%02X, no point block to parse, INT %d (%u poll(s) since "
                      "the previous line)", status, int_level, polls);
    }
#else
    (void)drv;
    (void)status;
    (void)points;
    (void)first_point;
#endif
}

static esp_err_t gt911_fetch_report(esp_lcd_touch_handle_t tp, gt911_driver_data_t *drv)
{
    uint8_t status = 0;
    uint8_t points = 0;
    const uint8_t status_clear = 0;
    uint8_t buf[GT911_REPORT_BYTES(GT911_MAX_TOUCH_POINTS)] = { 0 };

    /* A NACK here used to be logged by ESP_RETURN_ON_ERROR on every single LVGL
     * read. Return quietly instead: gt911_read_data() prints one rate-limited
     * line, applies the back-off and skips the checks in between. */
    const esp_err_t header_ret = gt911_read(drv, GT911_STATUS_REG, &status, sizeof(status));
    if (header_ret != ESP_OK) {
        return header_ret;
    }

    drv->diag_polls_since_log++;   /* TEMP DIAG: counts every poll that got an answer */

    /* bit7 set with 0 points (or more points than the glass has): the controller
     * puts that out while it has nothing to report, which this panel does in a
     * burst after its own reset. Writing 0x80|0 back in that state is what makes
     * it reset itself - and a reset re-latches its I2C address from the level of
     * INT. One confirm read after a short delay tells the two cases apart, and
     * only a header that still says "no report" afterwards is released. */
    for (int confirm = 0; confirm < GT911_NO_POINTS_CONFIRMS; confirm++) {
        points = (uint8_t)(status & GT911_STATUS_COUNT_MASK);
        if ((status & GT911_STATUS_READY) == 0 || (points > 0 && points <= GT911_MAX_TOUCH_POINTS)) {
            break;
        }

        vTaskDelay(pdMS_TO_TICKS(GT911_NO_POINTS_CONFIRM_MS));
        esp_err_t ret = gt911_read(drv, GT911_STATUS_REG, &status, sizeof(status));
        if (ret != ESP_OK) {
            return ret;
        }
    }
    points = (uint8_t)(status & GT911_STATUS_COUNT_MASK);

    if ((status & GT911_STATUS_READY) == 0) {
        /* No report waiting: there is no buffer to release and nothing to parse. */
        temp_gt911_diag(drv, status, 0, NULL);   /* TEMP DIAG */
        drv->touching = false;
        gt911_publish_points(tp, 0);
        return ESP_OK;
    }

    if (points == 0 || points > GT911_MAX_TOUCH_POINTS) {
        /* No GT911 report carries this many points, so the controller is not in
         * its normal reporting state (typically: it never got a usable panel
         * config). Release the buffer and report "no touch" instead of feeding
         * the caller whatever the registers happen to hold. */
        esp_err_t clear_ret = gt911_write(drv, GT911_STATUS_REG, &status_clear, 1);

        temp_gt911_diag(drv, status, 0, NULL);   /* TEMP DIAG */

        drv->touching = false;
        gt911_publish_points(tp, 0);

        /* Once at warning level: from here on the header is just released. */
        if (!drv->no_points_logged) {
            ESP_LOGW(TAG, "status 0x%02X reports %u points (max %u): the controller is not reporting normally",
                     status, points, (unsigned)GT911_MAX_TOUCH_POINTS);
            drv->no_points_logged = true;
        } else {
            ESP_LOGD(TAG, "status 0x%02X reports %u points (max %u): released the header",
                     status, points, (unsigned)GT911_MAX_TOUCH_POINTS);
        }

        ESP_RETURN_ON_ERROR(clear_ret, TAG, "clear the report header failed");
        return ESP_OK;
    }

    /* Header + one 8-byte block per point, all in a single transfer. */
    ESP_RETURN_ON_ERROR(gt911_read(drv, GT911_STATUS_REG, buf, GT911_REPORT_BYTES(points)), TAG,
                        "read the report failed");
    /* Release the buffer so the controller starts a new report. */
    ESP_RETURN_ON_ERROR(gt911_write(drv, GT911_STATUS_REG, &status_clear, 1), TAG,
                        "clear the report header failed");

    /* The controller is reporting normally again. */
    drv->touching = true;
    drv->no_points_logged = false;

    /* TEMP DIAG: the first point exactly as it sits in the report buffer. */
    {
        const uint16_t first_point[3] = {
            (uint16_t)(buf[1 + GT911_POINT_X_OFFSET] |
                       ((uint16_t)buf[1 + GT911_POINT_X_OFFSET + 1] << 8)),
            (uint16_t)(buf[1 + GT911_POINT_Y_OFFSET] |
                       ((uint16_t)buf[1 + GT911_POINT_Y_OFFSET + 1] << 8)),
            (uint16_t)(buf[1 + GT911_POINT_SIZE_OFFSET] |
                       ((uint16_t)buf[1 + GT911_POINT_SIZE_OFFSET + 1] << 8)),
        };

        temp_gt911_diag(drv, status, points, first_point);
    }

    /* The coordinates are stored raw: esp_lcd_touch_get_data() in the base
     * component applies the mirror/swap flags of the configuration. */
    if (points > (uint8_t)CONFIG_ESP_LCD_TOUCH_MAX_POINTS) {
        points = (uint8_t)CONFIG_ESP_LCD_TOUCH_MAX_POINTS;
    }

    portENTER_CRITICAL(&tp->data.lock);
    tp->data.points = points;
    for (uint8_t i = 0; i < points; i++) {
        const uint8_t *record = &buf[1 + i * GT911_POINT_BYTES];

        tp->data.coords[i].track_id = (uint8_t)(record[GT911_POINT_TRACK_ID_OFFSET] & 0x0F);
        tp->data.coords[i].x = (uint16_t)(record[GT911_POINT_X_OFFSET] |
                                          ((uint16_t)record[GT911_POINT_X_OFFSET + 1] << 8));
        tp->data.coords[i].y = (uint16_t)(record[GT911_POINT_Y_OFFSET] |
                                          ((uint16_t)record[GT911_POINT_Y_OFFSET + 1] << 8));
        tp->data.coords[i].strength = (uint16_t)(record[GT911_POINT_SIZE_OFFSET] |
                                         ((uint16_t)record[GT911_POINT_SIZE_OFFSET + 1] << 8));
    }
    portEXIT_CRITICAL(&tp->data.lock);

    ESP_LOGD(TAG, "report 0x%02X: %u point(s), first block at 0x%04X: %02X %02X %02X %02X %02X %02X %02X %02X",
             status, points, GT911_POINT_REG, buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7], buf[8]);

    return ESP_OK;
}

/* [PROJECT MOD] INT-gated reads.
 *
 * GT911 的 INT 是 **ACTIVE LOW**：空闲时由硬件上拉保持高电平（1），一旦有报告
 * 待读，控制器把 INT 拉低（0）。因此「高电平」才是"没有新报告"。
 *
 * 在这种状态下发起 I2C 读纯属浪费，而且正是这些空闲读撞上了同总线上其它设备
 * （ES8389 codec / 摄像头 SCCB），产生
 *   "I2C bus is still busy" -> "clear bus failed" -> 连续 5 次失败
 * -> cold reset 恢复（内部全是 vTaskDelay，实测阻塞 LVGL 任务 1261 ms）。
 *
 * 本板 INT 在 GPIO60，硬件上拉且只接 GT911，电平可信。为防极性/接线意外，
 * 仍保留一个 GT911_INT_GATE_FORCE_MS 的强制读看门狗。
 */
/* 2026-11-25: 500 -> 1000 ms。门控现在连"手指按住不动"也覆盖（见 gt911_read_data），
 * 真实读的次数本来就少，强制读再减半；它只是防 INT 极性/接线意外的保险。
 * 触摸响应不依赖它：真有报告时 INT 拉低，门控直接放行。 */
#define GT911_INT_GATE_FORCE_MS   (1000)

/* [PROJECT MOD 2026-11-26] 这个"驱动层限速"方案**已废弃，保持为 0**。
 *
 * 原意：已按住时不读 I2C，把移动期间的事务从 200/s 压到 75/s。
 * 实测后果（现场复现）：**点一下变成双击**。原因是 GT911 的报告必须被
 * "读 header + 读点块 + 写 0x814E=0" 完整消费掉，控制器才会产生下一条；
 * 跳过读 → 旧报告留在 buffer 里 → 下一次读又拿到同一条并再次 publish →
 * LVGL 看到 points 从 0 变 1 = 第二次按下 → 双击。
 * 另外"READY 但 0 点"必须走 gt911_fetch_report() 里的 confirm 握手再清，
 * 否则会触发芯片自复位，这条捷径连这一步也绕过了。
 *
 * 正确做法见 common_components/esp32_s31_korvo/esp32_s31_korvo.c：
 * **降低 LVGL touch indev 的读取周期**（BSP_TOUCH_INDEV_PERIOD_MS）。
 * 那样每次仍是完整的一次读取（报告被正常消费），只是问的次数变少，
 * 事务数同样线性下降，且不破坏协议。
 *
 * 想重新实验驱动层限速：改成 40，但要知道会引入双击。 */
#define GT911_TOUCH_MIN_READ_GAP_MS  (0)

#define GT911_TOUCH_MIN_READ_GAP_MS  (0)

static uint32_t s_int_gate_skipped;   /*!< reads not issued: INT said "idle" */
static uint32_t s_int_gate_reads;     /*!< reads actually issued */
static uint32_t s_int_gate_forced;    /*!< reads issued by the 500 ms watchdog */

/* Entry point of esp_lcd_touch_read_data(): poll the controller at the rate the
 * caller asks for (limited by idle_poll_interval_ms while nothing is touched) and
 * run the recovery once a burst of transfers failed. */
static esp_err_t gt911_read_data(esp_lcd_touch_handle_t tp)
{
    gt911_driver_data_t *drv = (gt911_driver_data_t *)tp->config.driver_data;

    ESP_RETURN_ON_FALSE(drv != NULL, ESP_ERR_INVALID_STATE, TAG, "the driver state is missing");

    /* I2C 事务计数汇总（GT911_TXN_LOG_PERIOD_MS 一行）。 */
    gt911_txn_log_periodic();

    /* Quiet window after a failed check: skip the whole read - no I2C traffic,
     * no error line, no recovery - until the back-off expires. LVGL keeps asking
     * every 15 ms, so without this a controller that stopped answering is polled
     * continuously and the reset+probe recovery runs in a tight loop. */
    if (drv->fail_backoff_until != 0 &&
        xTaskGetTickCount() < drv->fail_backoff_until) {
        /* Do not keep the last report alive while the controller is unreachable,
         * or LVGL would see a finger that is stuck down. Release the points once
         * at the start of the quiet window. */
        gt911_publish_points(tp, 0);
        drv->touching = false;
        return ESP_OK;
    }

    /* [PROJECT MOD] INT gate: INT is ACTIVE LOW on this panel - a HIGH level means
     * the hardware pull-up has it idle (no report pending), so skip the whole
     * transaction.
     *
     * 2026-11-25: 这层门控原来带 `!drv->touching` 条件（担心按住时有报告漏读），
     * 结果是"手指按住不动"的整个期间每 50 ms 硬读一次。而 GT911 在按住不动时
     * 坐标不变、不再产生新报告、INT 本来就是高电平，这些读全部是白撞总线 ——
     * 正是现场 `clear bus failed` / `transfer failed` 的主要来源之一。
     * 去掉该条件后：按住不动时同样跳过，只有真正产生新报告（INT 拉低）才读。
     * 极端情况（抬起那一下 INT 丢失）由下面的强制读看门狗兜底。 */
    if (drv->int_gpio_num != GPIO_NUM_NC) {
        if (gpio_get_level(drv->int_gpio_num) == 1) {
            const TickType_t gate_now = xTaskGetTickCount();
            if (drv->int_gate_forced_tick == 0) {
                /* First idle look of this boot: arm the watchdog and read once so
                 * the driver state is known. */
                drv->int_gate_forced_tick = gate_now;
            } else if ((gate_now - drv->int_gate_forced_tick) >=
                       pdMS_TO_TICKS(GT911_INT_GATE_FORCE_MS)) {
                /* Watchdog expired: read once (also re-arms the window). */
                drv->int_gate_forced_tick = gate_now;
                s_int_gate_forced++;
            } else {
                s_int_gate_skipped++;
                return ESP_OK;      /* idle: no I2C traffic, no error line */
            }
        }

        /* [PROJECT MOD 2026-11-26] 已按住时降采样。**当前宏为 0，整段不编译**：
         * 实测这个方案会让"点一下变双击"（跳过读 → 报告没被消费 → 重复 publish），
         * 详见 GT911_TOUCH_MIN_READ_GAP_MS 的说明。降频改在 LVGL indev 层做。 */
#if GT911_TOUCH_MIN_READ_GAP_MS > 0
        if (drv->touching &&
            (xTaskGetTickCount() - drv->last_poll_tick) <
                pdMS_TO_TICKS(GT911_TOUCH_MIN_READ_GAP_MS)) {
            s_int_gate_skipped++;
            return ESP_OK;
        }
#endif
    } else if (drv->idle_poll_interval_ms > 0 && !drv->touching) {
        /* 只有拿不到 INT 时才需要按固定周期节流：INT 可用时"读不读"已经由门控
         * 决定，而且有手指时应当立即放行，不该再被 idle_poll_interval_ms 拖慢。 */
        TickType_t now = xTaskGetTickCount();
        if ((now - drv->last_poll_tick) < pdMS_TO_TICKS(drv->idle_poll_interval_ms)) {
            return ESP_OK;
        }
    }
    drv->last_poll_tick = xTaskGetTickCount();
    s_int_gate_reads++;

    /* TEMP DIAG (step 2): one read-only look at the panel config area once the
     * controller has been running for a few seconds - the bring-up read happens
     * while it is still coming out of the software reset and answers nothing
     * useful (see gt911_config_probe()). Disabled with the rest of TEMP DIAG:
     * it is diagnostics only, no functional read depends on it. */
#if TEMP_GT911_DIAG_ENABLED
    if (!drv->diag_config_reread_done &&
        (xTaskGetTickCount() - drv->diag_boot_tick) >= pdMS_TO_TICKS(TEMP_GT911_DIAG_CONFIG_MS)) {
        drv->diag_config_reread_done = true;
        gt911_config_probe(drv, "some seconds into the run");
    }
#endif

    esp_err_t ret = gt911_fetch_report(tp, drv);
    if (ret != ESP_OK) {
        /* One rate-limited line + an exponentially growing quiet window.
         * Failure counting and the recovery request are untouched; they simply
         * no longer happen at the 15 ms LVGL refresh rate. */
        gt911_note_failure(drv, ret, GT911_STATUS_REG);
    } else {
        gt911_note_success(drv);
    }

    if (drv->recover_requested) {
        drv->recover_requested = false;
        (void)gt911_recover(drv);
    }

    return ret;
}

static bool gt911_get_xy(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength,
                         uint8_t *point_num, uint8_t max_point_num)
{
    ESP_RETURN_ON_FALSE(tp != NULL, false, TAG, "Touch controller handle can't be NULL");
    ESP_RETURN_ON_FALSE(x != NULL, false, TAG, "Pointer to the x coordinates array can't be NULL");
    ESP_RETURN_ON_FALSE(y != NULL, false, TAG, "Pointer to the y coordinates array can't be NULL");
    ESP_RETURN_ON_FALSE(point_num != NULL, false, TAG, "Pointer to number of touch points can't be NULL");
    ESP_RETURN_ON_FALSE(max_point_num > 0, false, TAG, "Array size must be equal or larger than 1");

    portENTER_CRITICAL(&tp->data.lock);
    *point_num = (tp->data.points > max_point_num ? max_point_num : tp->data.points);
    for (size_t i = 0; i < *point_num; i++) {
        x[i] = tp->data.coords[i].x;
        y[i] = tp->data.coords[i].y;

        if (strength) {
            strength[i] = tp->data.coords[i].strength;
        }
    }
    /* Invalidate: the report was handed over to the caller. */
    tp->data.points = 0;
    portEXIT_CRITICAL(&tp->data.lock);

    return (*point_num > 0);
}

static esp_err_t gt911_get_track_id(esp_lcd_touch_handle_t tp, uint8_t *track_id, uint8_t max_point_num)
{
    ESP_RETURN_ON_FALSE(tp != NULL, ESP_ERR_INVALID_ARG, TAG, "Touch controller handle can't be NULL");
    ESP_RETURN_ON_FALSE(track_id != NULL, ESP_ERR_INVALID_ARG, TAG, "Pointer to the track ID array can't be NULL");
    ESP_RETURN_ON_FALSE(max_point_num > 0, ESP_ERR_INVALID_ARG, TAG, "Array size must be equal or larger than 1");

    portENTER_CRITICAL(&tp->data.lock);
    for (int i = 0; i < max_point_num; i++) {
        track_id[i] = tp->data.coords[i].track_id;
    }
    portEXIT_CRITICAL(&tp->data.lock);

    return ESP_OK;
}

static esp_err_t gt911_del(esp_lcd_touch_handle_t tp)
{
    ESP_RETURN_ON_FALSE(tp != NULL, ESP_ERR_INVALID_ARG, TAG, "Touch point handle can't be NULL");

    gt911_driver_data_t *drv = (gt911_driver_data_t *)tp->config.driver_data;

    if (drv) {
        if (drv->dev) {
            /* The bus belongs to the caller: only this device is given back. */
            i2c_master_bus_rm_device(drv->dev);
        }
        free(drv);
    }
    free(tp);

    return ESP_OK;
}

/* --- Reset, address strap and recovery ------------------------------------
 *
 * A GT911 latches its I2C address from the level of INT at the instant its reset
 * is released, and it does that again whenever it resets itself. On this board
 * nothing pulls that line, so the level it has while the controller resets itself
 * is whatever the pad floats to - which is how a working controller can move from
 * 0x14 to 0x5D without anybody touching the hardware (the driver then only sees
 * NACKs until the bus counts as stuck). The way back is another reset with INT
 * held at the strap level, followed by a probe on both addresses: the sequence
 * below. */

/* ---------------------------------------------------------------------------
 * TEMP WIRE: do the reset line and the interrupt line reach the controller?
 *
 * This board carries a reworked LCD module whose touch lines are wired to
 * GPIO60/61 by hand. A controller that answers I2C, lets its registers be read
 * and written and still never reports a point is exactly what a reset line or an
 * interrupt line that does not reach it looks like - and both can be checked from
 * this side, because of how a GT911 is built:
 *
 *   1. RST asserted (low) keeps it in reset, so it stops answering its I2C
 *      address. If it keeps answering, its reset pin is not being driven.
 *   2. The level of INT while RST is released is the I2C address it latches
 *      (high -> 0x14, low -> 0x5D): driving INT low through a reset has to move
 *      it to the other address and driving it high has to move it back. If the
 *      address does not follow, INT does not reach the controller.
 *   3. INT held low must not silence it (INT low is one of the two addresses). If
 *      it goes silent there, the line wired as INT is a reset line.
 *
 * The check runs once, before the normal bring-up, and only logs: RST is left
 * released and INT a floating input, which is what the normal path expects.
 * See GT911触摸移植记录.md. Delete together with the rest of TEMP DIAG.
 * ------------------------------------------------------------------------- */
#define TEMP_GT911_WIRE_ENABLED (0)

#if TEMP_GT911_WIRE_ENABLED
/* Drive one of the two pins as an output at the given level: the strap part of
 * gt911_hw_reset(), without the reset. */
static esp_err_t temp_gt911_drive(gpio_num_t pin, int level)
{
    const gpio_config_t as_output = {
        .pin_bit_mask = BIT64(pin),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_RETURN_ON_ERROR(gpio_reset_pin(pin), TAG, "releasing GPIO%d failed", (int)pin);
    ESP_RETURN_ON_ERROR(gpio_config(&as_output), TAG, "GPIO%d as an output failed", (int)pin);

    return gpio_set_level(pin, level);
}

/* Hand a pin back the way the normal path leaves INT behind. */
static esp_err_t temp_gt911_release(gpio_num_t pin)
{
    ESP_RETURN_ON_ERROR(gpio_set_direction(pin, GPIO_MODE_INPUT), TAG, "GPIO%d as an input failed",
                        (int)pin);

    return gpio_set_pull_mode(pin, GPIO_FLOATING);
}

static bool temp_gt911_answers(gt911_driver_data_t *drv, uint8_t addr)
{
    return i2c_master_probe(drv->bus, addr, (int)drv->timeout_ms) == ESP_OK;
}

/* Both addresses on one line: which one answers is the whole point here. */
static void temp_gt911_probe_both(gt911_driver_data_t *drv, const char *when, uint8_t *ret_answered)
{
    const bool requested = temp_gt911_answers(drv, drv->dev_addr);
    const bool alternate = temp_gt911_answers(drv, drv->alt_addr);

    ESP_LOGI(TAG, "TEMP WIRE: %s: 0x%02X %s, 0x%02X %s", when, drv->dev_addr,
             requested ? "answered" : "silent", drv->alt_addr, alternate ? "answered" : "silent");

    if (ret_answered != NULL) {
        *ret_answered = requested ? drv->dev_addr : (alternate ? drv->alt_addr : 0);
    }
}

/* One cold reset with INT driven at the given level, and the address that came of
 * it. INT goes back to being the floating input of normal operation right after:
 * the level has done its job at the moment RST went high. */
static uint8_t temp_gt911_strap_reset(gt911_driver_data_t *drv, int level, const char *what)
{
    uint8_t answered = 0;

    if (temp_gt911_drive(drv->int_gpio_num, level) != ESP_OK ||
        temp_gt911_drive(drv->rst_gpio_num, 0) != ESP_OK) {
        ESP_LOGW(TAG, "TEMP WIRE: driving the pins for \"%s\" failed", what);
        return 0;
    }

    vTaskDelay(pdMS_TO_TICKS(GT911_RESET_LOW_MS));
    (void)gpio_set_level(drv->rst_gpio_num, 1);
    vTaskDelay(pdMS_TO_TICKS(drv->reset_release_ms));
    (void)temp_gt911_release(drv->int_gpio_num);
    vTaskDelay(pdMS_TO_TICKS(GT911_INT_SETTLE_MS));

    temp_gt911_probe_both(drv, what, &answered);

    return answered;
}

/* The three checks above, in the order the module is brought up, each with the
 * verdict that tells where to look on the board. */
static void temp_gt911_wire_check(gt911_driver_data_t *drv)
{
    uint8_t answered = 0;

    ESP_LOGW(TAG, "TEMP WIRE: checking RST GPIO%d and INT GPIO%d, the two lines the touch module of "
                  "this board was reworked onto", (int)drv->rst_gpio_num, (int)drv->int_gpio_num);

    temp_gt911_probe_both(drv, "as the board came up", NULL);
    (void)temp_gt911_strap_reset(drv, drv->strap_level, "cold reset with INT at the strap level");

    /* 1. RST asserted: the controller has to go silent. */
    if (temp_gt911_drive(drv->rst_gpio_num, 0) == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(GT911_RESET_LOW_MS));
        temp_gt911_probe_both(drv, "with RST held low", &answered);

        if (answered != 0) {
            ESP_LOGE(TAG, "TEMP WIRE VERDICT: the controller answers at 0x%02X while its reset is "
                          "asserted, so RST GPIO%d does not reach the reset pin of the module - check "
                          "that solder joint (SDA/SCL and the supply are proven by the I2C traffic)",
                     answered, (int)drv->rst_gpio_num);
        } else {
            ESP_LOGI(TAG, "TEMP WIRE VERDICT: RST GPIO%d reaches the reset pin (the controller is "
                          "silent while it is asserted)", (int)drv->rst_gpio_num);
        }

        (void)gpio_set_level(drv->rst_gpio_num, 1);
        vTaskDelay(pdMS_TO_TICKS(drv->reset_release_ms));
        temp_gt911_probe_both(drv, "after RST was released again", NULL);
    }

    /* 2. INT held low must not silence the controller. */
    if (temp_gt911_drive(drv->int_gpio_num, 0) == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(GT911_RESET_LOW_MS));
        temp_gt911_probe_both(drv, "with INT held low", &answered);

        if (answered == 0) {
            ESP_LOGE(TAG, "TEMP WIRE VERDICT: the controller goes silent while INT GPIO%d is held "
                          "low, so that line behaves like a reset: RST and INT look swapped on this "
                          "board, or GPIO%d is wired to the reset pin",
                     (int)drv->int_gpio_num, (int)drv->int_gpio_num);
        } else {
            ESP_LOGI(TAG, "TEMP WIRE VERDICT: INT GPIO%d behaves like an interrupt line (holding it "
                          "low does not silence the controller)", (int)drv->int_gpio_num);
        }

        (void)temp_gt911_release(drv->int_gpio_num);
        vTaskDelay(pdMS_TO_TICKS(GT911_INT_SETTLE_MS));
        temp_gt911_probe_both(drv, "after INT was released again", NULL);
    }

    /* 3. The address has to follow the INT level through a reset. */
    {
        const uint8_t high_addr = (drv->strap_level == 1) ? drv->dev_addr : drv->alt_addr;
        const uint8_t low_addr = (drv->strap_level == 1) ? drv->alt_addr : drv->dev_addr;
        const uint8_t at_low = temp_gt911_strap_reset(drv, 0, "cold reset with INT driven low");
        const uint8_t at_high = temp_gt911_strap_reset(drv, 1, "cold reset with INT driven high");

        if (at_low == low_addr && at_high == high_addr) {
            ESP_LOGI(TAG, "TEMP WIRE VERDICT: INT GPIO%d reaches the strap pin (the address followed "
                          "the level through the reset: 0x%02X with INT low, 0x%02X with INT high)",
                     (int)drv->int_gpio_num, at_low, at_high);
        } else if (at_low == at_high) {
            ESP_LOGE(TAG, "TEMP WIRE VERDICT: the address stayed 0x%02X through both resets, so INT "
                          "GPIO%d does not reach the controller - check that solder joint",
                     at_low, (int)drv->int_gpio_num);
        } else {
            ESP_LOGW(TAG, "TEMP WIRE VERDICT: the address followed INT only partly (0x%02X with INT "
                          "low, 0x%02X with INT high): INT GPIO%d is held at a level instead of "
                          "floating", at_low, at_high, (int)drv->int_gpio_num);
        }
    }
}
#endif /* TEMP_GT911_WIRE_ENABLED */

/* Cold reset with the address strap, the sequence of the reference driver: INT is
 * driven as an output to the strap level (the controller must see that level when
 * RST goes high), RST is pulsed low, and INT goes back to being the input the
 * interrupt line is in normal operation. */
static esp_err_t gt911_hw_reset(gt911_driver_data_t *drv)
{
    ESP_RETURN_ON_FALSE(drv->rst_gpio_num != GPIO_NUM_NC && drv->int_gpio_num != GPIO_NUM_NC,
                        ESP_ERR_INVALID_STATE, TAG,
                        "the bus configuration carries no RST/INT pin: the caller owns the reset");

    /* One exit for both outcomes: the [LOCAL PATCH 2026-09-30] block at the release_pins
     * label below hands the pads back even when a step of the sequence fails, so every
     * step that can fail jumps there instead of returning on its own. */
    esp_err_t ret = ESP_OK;

    /* gpio_reset_pin() comes first: the pad may still carry a configuration (an
     * earlier attempt, or the caller), it selects the GPIO function again and it revokes
     * the pin. gpio_config() reserves a pin it configures as an output and gpio_reset_pin()
     * is what revokes that reservation again, so each round hands the pins back instead of
     * leaving them reserved for the rest of the run. */
    gpio_config_t pin_as_output = {
        .pin_bit_mask = BIT64(drv->int_gpio_num),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_GOTO_ON_ERROR(gpio_reset_pin(drv->int_gpio_num), release_pins, TAG, "releasing INT failed");
    ESP_GOTO_ON_ERROR(gpio_config(&pin_as_output), release_pins, TAG,
                      "configuring INT as an output failed");
    ESP_GOTO_ON_ERROR(gpio_set_level(drv->int_gpio_num, drv->strap_level), release_pins, TAG,
                      "driving INT failed");

    pin_as_output.pin_bit_mask = BIT64(drv->rst_gpio_num);
    ESP_GOTO_ON_ERROR(gpio_reset_pin(drv->rst_gpio_num), release_pins, TAG, "releasing RST failed");
    ESP_GOTO_ON_ERROR(gpio_config(&pin_as_output), release_pins, TAG,
                      "configuring RST as an output failed");
    ESP_GOTO_ON_ERROR(gpio_set_level(drv->rst_gpio_num, 0), release_pins, TAG, "asserting RST failed");
    vTaskDelay(pdMS_TO_TICKS(GT911_RESET_LOW_MS));
    ESP_GOTO_ON_ERROR(gpio_set_level(drv->rst_gpio_num, 1), release_pins, TAG, "releasing RST failed");

    /* The controller loads its panel config from flash in this window. */
    vTaskDelay(pdMS_TO_TICKS(drv->reset_release_ms));

    /* Hold the level for one more instant, then hand INT back as the input it is in
     * normal operation. gpio_set_direction()/gpio_set_pull_mode() are used instead of
     * gpio_config() here: configuring a pin as an input right after it was configured as
     * an output makes the GPIO driver log "conflict found for GPIO[n]" (the pin is reserved
     * by this driver itself, so the warning is a false alarm), and the pad ends up in the
     * same state the gpio_config() call produced: input enabled, output disabled, no pull. */
    ESP_GOTO_ON_ERROR(gpio_set_level(drv->int_gpio_num, drv->strap_level), release_pins, TAG,
                      "holding INT failed");
    ESP_GOTO_ON_ERROR(gpio_set_direction(drv->int_gpio_num, GPIO_MODE_INPUT), release_pins, TAG,
                      "configuring INT as an input failed");
    ESP_GOTO_ON_ERROR(gpio_set_pull_mode(drv->int_gpio_num, GPIO_FLOATING), release_pins, TAG,
                      "releasing the pull of INT failed");
    vTaskDelay(pdMS_TO_TICKS(GT911_INT_SETTLE_MS));

    {
        const int floating = gpio_get_level(drv->int_gpio_num);
        ESP_LOGI(TAG, "cold reset done (INT GPIO%d drove %d while RST was released, the pad now floats at %d)",
                 (int)drv->int_gpio_num, (int)drv->strap_level, floating);
        if (floating != drv->strap_level) {
            ESP_LOGW(TAG, "INT floats at %d while the controller latched its address at level %d: nothing holds "
                          "this line at the strap level, so a reset of the controller re-latches the other "
                          "address (this driver probes for it, a pull on the line is the cleaner fix)",
                     floating, (int)drv->strap_level);
        }
    }

release_pins:
    /* [LOCAL PATCH 2026-10-01] RST is left *held high* by its internal pull-up,
     * not floating. The reset pulse is over once RST has been driven high again
     * and the controller has loaded its panel config, but the pad has to keep RST
     * at the inactive level afterwards. Left as a floating input nothing defines
     * that level any more on this board (the module carries no pull-up on the RST
     * line, that assumption below was wrong), so RST follows whatever the
     * neighbouring pads couple into it, the controller re-latches its I2C address
     * or resets at random, and the bring-up plus the frame path that shares the
     * bus with the camera come up broken. An *input with its internal pull-up
     * enabled* keeps RST high while the pad is not driven push-pull any more -
     * which is what used to fight the BOOT key and the RTS line of the USB bridge
     * (DTR -> EN, RTS -> GPIO61) and showed up as an occasional "Failed to connect
     * ... No serial data received" while flashing. The next call drives RST again
     * - the gpio_reset_pin() / gpio_config() pair at the top of this function
     * reclaims the pad - so the recovery path of gt911_recover() is unaffected.
     *
     * The label above is what makes this true on the failure path as well: a step
     * that failed after RST had already been configured as an output used to return
     * with the pad still driving push-pull high, i.e. in exactly the state this
     * patch exists to avoid. INT (GPIO60) is handed back floating, which is the
     * state normal operation leaves it in (the controller drives that line); doing
     * that before INT was ever driven is a no-op. */
    (void)gpio_set_direction(drv->rst_gpio_num, GPIO_MODE_INPUT);
    (void)gpio_set_pull_mode(drv->rst_gpio_num, GPIO_PULLUP_ONLY);
    (void)gpio_set_direction(drv->int_gpio_num, GPIO_MODE_INPUT);
    (void)gpio_set_pull_mode(drv->int_gpio_num, GPIO_FLOATING);
    vTaskDelay(pdMS_TO_TICKS(1));   /* let the pull settle before it is read back */

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "RST GPIO%d left held high by its pull-up (level %d), INT GPIO%d floating: nothing drives "
                      "that pad push-pull, so the BOOT key and the programmer keep it shared",
                 (int)drv->rst_gpio_num, gpio_get_level(drv->rst_gpio_num), (int)drv->int_gpio_num);
    } else {
        ESP_LOGW(TAG, "RST GPIO%d left held high by its pull-up after the failed step above (%s), level %d",
                 (int)drv->rst_gpio_num, esp_err_to_name(ret), gpio_get_level(drv->rst_gpio_num));
    }

    return ret;
}

/* Which of the two addresses the controller can latch answers right now? These
 * are bare address transfers: they also report a controller that is on the bus
 * but not answering yet, and a bus that another device is holding. */
static uint8_t gt911_probe_addresses(gt911_driver_data_t *drv, uint8_t first, uint8_t second)
{
    const uint8_t addrs[2] = { first, second };
    uint8_t found = 0;

    for (size_t i = 0; i < 2; i++) {
        if (addrs[i] == 0 || (i == 1 && addrs[1] == addrs[0])) {
            continue;
        }

        const esp_err_t ret = i2c_master_probe(drv->bus, addrs[i], (int)drv->timeout_ms);
        ESP_LOGI(TAG, "I2C address probe 0x%02X: %s", addrs[i],
                 (ret == ESP_OK) ? "answered" : esp_err_to_name(ret));

        if (ret == ESP_OK && found == 0) {
            found = addrs[i];
        }
    }

    return found;
}

/* The other address the controller can latch, for a caller that names only one
 * of the two. */
static uint8_t gt911_other_address(uint8_t addr)
{
    return (addr == ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_ALT) ? ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS
                                                           : ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_ALT;
}

/* Create the device this driver talks through, on the address that answered. */
static esp_err_t gt911_bind(gt911_driver_data_t *drv, uint8_t addr)
{
    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = drv->scl_speed_hz,
        .scl_wait_us = drv->scl_wait_us,
    };

    if (drv->dev) {
        ESP_RETURN_ON_ERROR(i2c_master_bus_rm_device(drv->dev), TAG, "removing the I2C device failed");
        drv->dev = NULL;
    }

    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(drv->bus, &dev_config, &drv->dev), TAG,
                        "adding the I2C device at 0x%02X failed", addr);
    drv->dev_addr = addr;

    return ESP_OK;
}

/* Reset, probe and bring up again - up to GT911_RECOVER_ROUNDS times, the number
 * of retries the reference driver uses for its reset. This runs on the task that
 * polls the controller and blocks it for up to ~1 s; that is acceptable, because a
 * touch is lost anyway while the controller is in this state. */
static esp_err_t gt911_recover(gt911_driver_data_t *drv)
{
    if (drv->rst_gpio_num == GPIO_NUM_NC || drv->int_gpio_num == GPIO_NUM_NC) {
        ESP_LOGE(TAG, "the controller stopped answering at 0x%02X but the bus configuration carries no "
                      "RST/INT pin: this driver cannot reset it, touch stays dead until the caller does",
                 drv->dev_addr);
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGW(TAG, "recovering the controller after %u failed transfers in a row at 0x%02X "
                  "(SDA GPIO%d level %d, SCL GPIO%d level %d, INT GPIO%d level %d)",
             (unsigned)drv->fail_count, drv->dev_addr,
             (int)drv->sda_gpio_num, (drv->sda_gpio_num == GPIO_NUM_NC) ? -1 : gpio_get_level(drv->sda_gpio_num),
             (int)drv->scl_gpio_num, (drv->scl_gpio_num == GPIO_NUM_NC) ? -1 : gpio_get_level(drv->scl_gpio_num),
             (int)drv->int_gpio_num, gpio_get_level(drv->int_gpio_num));

    /* 运行期恢复不必等开机的冷启动窗口：临时把 RST 释放等待压到
     * GT911_RECOVER_RELEASE_MS，所有出口（成功 / 失败）都恢复原值。 */
    const uint32_t saved_release_ms = drv->reset_release_ms;
    drv->reset_release_ms = GT911_RECOVER_RELEASE_MS;

    esp_err_t result = ESP_ERR_NOT_FOUND;
    for (uint8_t round = 1; round <= GT911_RECOVER_ROUNDS; round++) {
        if (drv->dev) {
            (void)i2c_master_bus_rm_device(drv->dev);
            drv->dev = NULL;
        }

        /* The transfers that failed may have left the controller in the state the master
         * driver resets before it starts a transfer (the hardware reports the bus as busy
         * and every later transfer returns before it is put on the bus). The public way out
         * of that state is i2c_master_bus_reset(); its result is logged, because it also
         * tells a bus another device is holding from a controller that had to be reset. */
        const esp_err_t bus_reset_ret = i2c_master_bus_reset(drv->bus);
        if (bus_reset_ret != ESP_OK) {
            ESP_LOGW(TAG, "round %u: i2c_master_bus_reset() returned %s", round,
                     esp_err_to_name(bus_reset_ret));
        }

        const esp_err_t reset_ret = gt911_hw_reset(drv);
        if (reset_ret != ESP_OK) {
            ESP_LOGE(TAG, "round %u: %s", round, esp_err_to_name(reset_ret));
            result = reset_ret;
            goto out;
        }

        const uint8_t answered = gt911_probe_addresses(drv, drv->dev_addr, drv->alt_addr);

        if (answered == 0) {
            ESP_LOGW(TAG, "round %u: neither 0x%02X nor 0x%02X answered after the reset", round,
                     drv->dev_addr, drv->alt_addr);
        } else if (gt911_bind(drv, answered) == ESP_OK && gt911_bringup(drv) == ESP_OK) {
            drv->fail_count = 0;
            drv->bus_busy_logged = false;
            drv->touching = false;
            drv->no_points_logged = false;
            ESP_LOGI(TAG, "recovery round %u done: the controller answers at I2C 0x%02X again (%ux%u)",
                     round, drv->dev_addr, drv->panel_x_max, drv->panel_y_max);
            result = ESP_OK;
            goto out;
        } else {
            ESP_LOGW(TAG, "round %u: 0x%02X answered but the bring-up failed", round, answered);
            if (drv->dev) {
                (void)i2c_master_bus_rm_device(drv->dev);
                drv->dev = NULL;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(GT911_RECOVER_RETRY_MS));
    }

    ESP_LOGE(TAG, "the controller did not come back after %u reset rounds: touch stays dead until a later "
                  "recovery succeeds", (unsigned)GT911_RECOVER_ROUNDS);
out:
    drv->reset_release_ms = saved_release_ms;
    return result;
}

/* --- Public API ---------------------------------------------------------- */

esp_err_t esp_lcd_touch_new_i2c_gt911(i2c_master_bus_handle_t bus,
                                      const esp_lcd_touch_gt911_bus_config_t *bus_config,
                                      const esp_lcd_touch_config_t *config,
                                      esp_lcd_touch_handle_t *ret_tp)
{
    ESP_RETURN_ON_FALSE(bus != NULL, ESP_ERR_INVALID_ARG, TAG, "the I2C bus handle can't be NULL");
    ESP_RETURN_ON_FALSE(bus_config != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "Pointer to the bus configuration can't be NULL");
    ESP_RETURN_ON_FALSE(config != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "Pointer to the touch controller configuration can't be NULL");
    ESP_RETURN_ON_FALSE(ret_tp != NULL, ESP_ERR_INVALID_ARG, TAG,
                        "Pointer to the touch controller handle can't be NULL");

    esp_err_t ret = ESP_OK;
    esp_lcd_touch_handle_t gt911 = NULL;
    gt911_driver_data_t *drv = NULL;

    /* The controller is reached through its own I2C device: an
     * esp_lcd_panel_io_i2c device would leave this driver with the 2500 us SCL
     * wait of the IDF default, which this panel exceeds on the shared bus. */
    drv = calloc(1, sizeof(gt911_driver_data_t));
    ESP_GOTO_ON_FALSE(drv, ESP_ERR_NO_MEM, err, TAG, "no mem for the driver state");

    drv->bus = bus;
    drv->timeout_ms = bus_config->transaction_timeout_ms ? bus_config->transaction_timeout_ms
                      : GT911_DEFAULT_XFER_TIMEOUT_MS;
    drv->scl_speed_hz = bus_config->scl_speed_hz;
    drv->scl_wait_us = bus_config->scl_wait_us ? bus_config->scl_wait_us : GT911_DEFAULT_SCL_WAIT_US;
    drv->dev_addr = bus_config->dev_addr;
    drv->alt_addr = bus_config->alt_dev_addr ? bus_config->alt_dev_addr
                                             : gt911_other_address(bus_config->dev_addr);
    drv->rst_gpio_num = bus_config->rst_gpio_num;
    drv->int_gpio_num = bus_config->int_gpio_num;
    drv->sda_gpio_num = bus_config->sda_gpio_num;
    drv->scl_gpio_num = bus_config->scl_gpio_num;
    /* The strap level has to be the level INT has in normal operation: the
     * controller latches its address from that level when it resets itself, and
     * 0x14 goes with INT high, 0x5D with INT low. Hence the default: derive it
     * from the address instead of making every caller repeat it. */
    drv->strap_level = (bus_config->strap_level == ESP_LCD_TOUCH_GT911_STRAP_FROM_ADDRESS)
                       ? ((bus_config->dev_addr == ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_ALT) ? 1 : 0)
                       : bus_config->strap_level;
    drv->recover_after_failures = (bus_config->recover_after_failures == ESP_LCD_TOUCH_GT911_RECOVER_DISABLED)
                                  ? 0
                                  : (bus_config->recover_after_failures ? bus_config->recover_after_failures
                                                                        : ESP_LCD_TOUCH_GT911_RECOVER_DEFAULT);
    drv->idle_poll_interval_ms = bus_config->idle_poll_interval_ms;
    drv->diag_boot_tick = xTaskGetTickCount();   /* TEMP DIAG (step 2) */
    drv->reset_release_ms = bus_config->reset_release_ms ? bus_config->reset_release_ms
                                                         : GT911_DEFAULT_RESET_RELEASE_MS;

    gt911 = calloc(1, sizeof(esp_lcd_touch_t));
    ESP_GOTO_ON_FALSE(gt911, ESP_ERR_NO_MEM, err, TAG, "no mem for the touch handle");

    /* Only the callbacks this driver implements are set: no RST/INT handling of
     * the base component (it would reset the controller with those pins and wait
     * for an interrupt edge) and no hardware mirroring, so the base component
     * applies the mirror/swap flags in software. */
    gt911->read_data = gt911_read_data;
    gt911->get_xy = gt911_get_xy;
    gt911->get_track_id = gt911_get_track_id;
    gt911->del = gt911_del;
    gt911->data.lock.owner = portMUX_FREE_VAL;
    memcpy(&gt911->config, config, sizeof(esp_lcd_touch_config_t));
    gt911->config.driver_data = drv;

    /* The controller is strapped to the address it shows now. When this driver
     * owns RST and INT it does the cold reset itself, because the address is
     * latched from the level of INT while RST is released: both addresses are
     * probed afterwards and the one that answers is the one used. Without those
     * pins the caller has done all that and the device is created on the address
     * it asked for. */
    if (drv->rst_gpio_num != GPIO_NUM_NC && drv->int_gpio_num != GPIO_NUM_NC) {
#if TEMP_GT911_WIRE_ENABLED
        temp_gt911_wire_check(drv);   /* TEMP WIRE */
#endif
#if TEMP_GT911_PRERESET_READ
        temp_gt911_prereset_read(drv);   /* TEMP PRE-RESET (step 6) */
#endif
#if TEMP_GT911_SKIP_COLD_RESET
        /* Step 11: the controller is not reset at all, RST only held inactive and
         * INT left floating; both addresses are probed below as usual. */
        temp_gt911_hands_off(drv);
#else
        ESP_GOTO_ON_ERROR(gt911_hw_reset(drv), err, TAG, "resetting the controller failed");
#endif

        const uint8_t answered = gt911_probe_addresses(drv, bus_config->dev_addr, drv->alt_addr);

        if (answered == 0) {
            ESP_LOGW(TAG, "neither 0x%02X nor 0x%02X answered after the reset: trying 0x%02X, the transfer "
                          "will tell", bus_config->dev_addr, drv->alt_addr, bus_config->dev_addr);
        } else if (answered != bus_config->dev_addr) {
            ESP_LOGW(TAG, "the controller latched 0x%02X and not the requested 0x%02X (INT was driven %d "
                          "while RST was released)", answered, bus_config->dev_addr, (int)drv->strap_level);
        }

        ESP_GOTO_ON_ERROR(gt911_bind(drv, answered ? answered : bus_config->dev_addr), err, TAG,
                          "creating the I2C device of the controller failed");
    } else {
        ESP_GOTO_ON_ERROR(gt911_bind(drv, bus_config->dev_addr), err, TAG,
                          "creating the I2C device of the controller failed");
    }

#if TEMP_GT911_NVM_COMMIT
    /* Step 10: ask the controller to keep a table before the bring-up looks at the
     * area (temp_gt911_nvm_commit() prints the verdict). */
    temp_gt911_nvm_commit(drv);
#endif
    ESP_GOTO_ON_ERROR(gt911_bringup(drv), err, TAG, "the GT911 bring-up failed");

    /* A GT911 reports coordinates in the range of its own panel config: hand that
     * range over, because both the mirroring of the base component and the scale
     * the caller maps onto the display are computed from it. */
    if (drv->geometry_valid) {
        if (drv->panel_x_max != gt911->config.x_max || drv->panel_y_max != gt911->config.y_max) {
            ESP_LOGI(TAG, "the controller reports %ux%u coordinates (the caller assumed %ux%u)",
                     drv->panel_x_max, drv->panel_y_max, gt911->config.x_max, gt911->config.y_max);
        }
        gt911->config.x_max = drv->panel_x_max;
        gt911->config.y_max = drv->panel_y_max;
    } else {
        ESP_LOGW(TAG, "the controller reports no usable output range: mirroring keeps using %ux%u",
                 gt911->config.x_max, gt911->config.y_max);
    }

    /* From here on the driver may reset the controller by itself when it stops
     * answering (bus_config->recover_after_failures). */
    drv->ready = true;

    *ret_tp = gt911;
    ESP_LOGI(TAG, "GT911 ready at I2C 0x%02X (%u kHz, SCL hold tolerance %u us, %u ms transfer timeout, "
                  "%u ms idle poll interval, recovery after %u failures)",
             drv->dev_addr, (unsigned)(bus_config->scl_speed_hz / 1000), (unsigned)drv->scl_wait_us,
             (unsigned)drv->timeout_ms, (unsigned)drv->idle_poll_interval_ms,
             (unsigned)drv->recover_after_failures);
    return ESP_OK;

err:
    if (gt911) {
        /* Frees the device and the driver state as well. */
        gt911_del(gt911);
    } else if (drv) {
        if (drv->dev) {
            i2c_master_bus_rm_device(drv->dev);
        }
        free(drv);
    }
    ESP_LOGE(TAG, "GT911 initialization failed!");
    return ret;
}

/* [PROJECT MOD] Diagnostics for the INT-gated read path: how many reads were
 * skipped because INT said "idle", how many were actually issued, how many of
 * those came from the 500 ms watchdog, and the INT level right now. */
esp_err_t esp_lcd_touch_gt911_get_int_gate_stats(esp_lcd_touch_handle_t tp,
                                                 uint32_t *skipped, uint32_t *reads,
                                                 uint32_t *forced, int *int_level)
{
    ESP_RETURN_ON_FALSE(tp != NULL, ESP_ERR_INVALID_ARG, TAG, "Touch controller handle can't be NULL");

    gt911_driver_data_t *drv = (gt911_driver_data_t *)tp->config.driver_data;
    ESP_RETURN_ON_FALSE(drv != NULL, ESP_ERR_INVALID_STATE, TAG, "the driver state is missing");

    if (skipped != NULL) {
        *skipped = s_int_gate_skipped;
    }
    if (reads != NULL) {
        *reads = s_int_gate_reads;
    }
    if (forced != NULL) {
        *forced = s_int_gate_forced;
    }
    if (int_level != NULL) {
        *int_level = (drv->int_gpio_num == GPIO_NUM_NC) ? -1 : gpio_get_level(drv->int_gpio_num);
    }
    return ESP_OK;
}

esp_err_t esp_lcd_touch_gt911_get_geometry(esp_lcd_touch_handle_t tp, uint16_t *x_max, uint16_t *y_max)
{
    ESP_RETURN_ON_FALSE(tp != NULL, ESP_ERR_INVALID_ARG, TAG, "Touch controller handle can't be NULL");
    ESP_RETURN_ON_FALSE(x_max != NULL, ESP_ERR_INVALID_ARG, TAG, "Pointer to the x range can't be NULL");
    ESP_RETURN_ON_FALSE(y_max != NULL, ESP_ERR_INVALID_ARG, TAG, "Pointer to the y range can't be NULL");

    gt911_driver_data_t *drv = (gt911_driver_data_t *)tp->config.driver_data;
    ESP_RETURN_ON_FALSE(drv != NULL, ESP_ERR_INVALID_STATE, TAG, "the driver state is missing");

    *x_max = drv->panel_x_max;
    *y_max = drv->panel_y_max;

    return drv->geometry_valid ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t esp_lcd_touch_gt911_get_address(esp_lcd_touch_handle_t tp, uint8_t *addr)
{
    ESP_RETURN_ON_FALSE(tp != NULL, ESP_ERR_INVALID_ARG, TAG, "Touch controller handle can't be NULL");
    ESP_RETURN_ON_FALSE(addr != NULL, ESP_ERR_INVALID_ARG, TAG, "Pointer to the address can't be NULL");

    gt911_driver_data_t *drv = (gt911_driver_data_t *)tp->config.driver_data;
    ESP_RETURN_ON_FALSE(drv != NULL, ESP_ERR_INVALID_STATE, TAG, "the driver state is missing");

    *addr = drv->dev_addr;

    return ESP_OK;
}

esp_err_t esp_lcd_touch_gt911_recover(esp_lcd_touch_handle_t tp)
{
    ESP_RETURN_ON_FALSE(tp != NULL, ESP_ERR_INVALID_ARG, TAG, "Touch controller handle can't be NULL");

    gt911_driver_data_t *drv = (gt911_driver_data_t *)tp->config.driver_data;
    ESP_RETURN_ON_FALSE(drv != NULL, ESP_ERR_INVALID_STATE, TAG, "the driver state is missing");

    return gt911_recover(drv);
}
