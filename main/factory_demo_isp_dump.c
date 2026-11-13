/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * OV3660 ISP 主要参数 dump（供移植到其它厂家的 OV3660 模组）
 *
 * 原理：OV3660 是内置 ISP 的 sensor（esp_cam_sensor 驱动的 isp_info 为 NULL），
 * 它的 ISP 参数就是传感器内部的 ISP 寄存器。esp_video 通过
 * V4L2_CTRL_CLASS_ESP_CAM_IOCTL 把 esp_cam_sensor 的 ioctl（ESP_CAM_SENSOR_IOC_G_REG）
 * 透传到应用层，因此这里直接 open("/dev/video2") 逐寄存器读回。
 *
 * esp_video_open() 是引用计数实现（reference++），BSP camera 已经打开过该设备，
 * 这里第二次 open 只是增加引用，不会重复初始化 DVP/sensor；close 时同理只减少引用。
 *
 * 寄存器名称按 OV3660 datasheet 与本仓库 ov3660_regs.h / ov3660_settings.h 的注释整理，
 * 个别只能以地址命名的寄存器直接写成 "XXX_地址" 形式，便于对着 datasheet 核对。
 */

#include "factory_demo_isp_dump.h"

#if FACTORY_ISP_DUMP_ENABLE

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_cam_sensor_types.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "linux/videodev2.h"

static const char *TAG = "ov3660_isp";

#define ISP_DUMP_TASK_STACK      4096
#define ISP_DUMP_TASK_PRIORITY   4
#define ISP_DUMP_LINE_MAX        224    /* 单行日志缓冲区大小 */
#define ISP_DUMP_REGS_PER_LINE   6      /* 逐寄存器行每行打印个数 */
#define ISP_DUMP_PASTE_PER_LINE  4      /* 可粘贴表每行个数 */
#define ISP_DUMP_MAX_REGS        96     /* 分组表寄存器总数上限（当前 79 个）*/

/* ---------------------------------------------------------------------------
 * 寄存器分组表
 * 组内顺序 = SCCB 读取顺序 = 可粘贴表输出顺序，每组以 {0, NULL} 结尾。
 * ------------------------------------------------------------------------- */
typedef struct {
    uint16_t addr;
    const char *name;
} isp_reg_desc_t;

static const isp_reg_desc_t s_regs_timing[] = {
    {0x3808, "X_OUTPUT_SIZE_H"},
    {0x3809, "X_OUTPUT_SIZE_L"},
    {0x380a, "Y_OUTPUT_SIZE_H"},
    {0x380b, "Y_OUTPUT_SIZE_L"},
    {0x380c, "X_TOTAL_SIZE_H(HTS)"},
    {0x380d, "X_TOTAL_SIZE_L"},
    {0x380e, "Y_TOTAL_SIZE_H(VTS)"},
    {0x380f, "Y_TOTAL_SIZE_L"},
    {0x3814, "X_INCREMENT(subsample)"},
    {0x3815, "Y_INCREMENT(subsample)"},
    {0x3820, "TC_REG20(vflip/vbin)"},
    {0x3821, "TC_REG21(hmirror/hbin)"},
    {0x3824, "PCLK_RATIO"},
    {0x460c, "VFIFO_CTRL0C(pclk_man)"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_pll[] = {
    {0x303b, "SC_PLLS_CTRL1(multiplier)"},
    {0x303d, "SC_PLLS_CTRL3(prediv/root)"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_isp_top[] = {
    {0x501f, "FORMAT_CTRL(isp_in_fmt)"},
    {0x4300, "FORMAT_CTRL00(dvp_out_fmt)"},
    {0x5000, "ISP_CONTROL_00"},
    {0x5001, "ISP_CONTROL_01"},
    {0x5002, "ISP_CONTROL_02"},
    {0x5480, "GAMMA_ENABLE"},
    {0x503d, "PRE_ISP_TEST_SETTING_1"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_aec[] = {
    {0x3503, "AEC_PK_MANUAL"},
    {0x3500, "EXP[19:16]"},
    {0x3501, "EXP[15:8]"},
    {0x3502, "EXP[7:0]"},
    {0x3508, "AGC_GAIN_INT"},
    {0x3509, "AGC_GAIN_FRAC"},
    {0x3a18, "AGC_CEILING_H"},
    {0x3a19, "AGC_CEILING_L"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_ae_target[] = {
    {0x3a0f, "AE_TARGET_AVG_H"},
    {0x3a10, "AE_TARGET_AVG_L"},
    {0x3a1b, "AE_TARGET_MAX_H"},
    {0x3a1e, "AE_TARGET_MAX_L"},
    {0x3a11, "AE_STABLE_ZONE_H"},
    {0x3a1f, "AE_STABLE_ZONE_L"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_banding[] = {
    {0x3a00, "AEC_CTRL"},
    {0x3a08, "BAND_50HZ_STEP_H"},
    {0x3a09, "BAND_50HZ_STEP_L"},
    {0x3c00, "BAND_CTRL_0"},
    {0x3c01, "BAND_CTRL_1"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_awb_dyn[] = {
    {0x3406, "AWB_MANUAL_EN"},
    {0x3400, "AWB_R_GAIN_H"},
    {0x3401, "AWB_R_GAIN_L"},
    {0x3402, "AWB_G_GAIN_H"},
    {0x3403, "AWB_G_GAIN_L"},
    {0x3404, "AWB_B_GAIN_H"},
    {0x3405, "AWB_B_GAIN_L"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_awb_lim[] = {
    {0x5180, "AWB_CTRL00"},
    {0x5181, "AWB_CTRL01"},
    {0x5188, "AWB_CTRL08"},
    {0x5189, "AWB_CTRL09"},
    {0x5191, "AWB_MAX_GAIN"},
    {0x5192, "AWB_MIN_GAIN"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_ccm[] = {
    {0x5381, "CCM_CTRL01"},
    {0x5382, "CCM_CTRL02"},
    {0x5383, "CCM_CTRL03"},
    {0x5384, "CCM_CTRL04"},
    {0x5385, "CCM_CTRL05"},
    {0x5386, "CCM_CTRL06"},
    {0x5387, "CCM_CTRL07"},
    {0x5388, "CCM_CTRL08"},
    {0x5389, "CCM_CTRL09"},
    {0x538a, "CCM_CTRL0A"},
    {0x538b, "CCM_CTRL0B"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_sde[] = {
    {0x5580, "SDE_CTRL0"},
    {0x5583, "SDE_SAT_U"},
    {0x5584, "SDE_SAT_V"},
    {0x5588, "SDE_MODE"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_sharp[] = {
    {0x5302, "SHARP_LEVEL"},
    {0x5303, "SHARP_AUTO"},
    {0x5306, "DENOISE_OFFSET1"},
    {0x5307, "DENOISE_OFFSET2"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_blc[] = {
    {0x4002, "BLC_CTRL_4002"},
    {0x4003, "BLC_CTRL_4003"},
    {0x4005, "BLC_CTRL_4005"},
    {0, NULL},
};

static const isp_reg_desc_t s_regs_misc[] = {
    {0x5688, "ISP_MISC_5688"},
    {0x568f, "ISP_MISC_568f"},
    {0, NULL},
};

static const struct {
    const char *title;
    const isp_reg_desc_t *regs;
} s_isp_reg_groups[] = {
    {"TIMING/OUT",   s_regs_timing},
    {"PLL/CLOCK",    s_regs_pll},
    {"ISP-TOP/FMT",  s_regs_isp_top},
    {"AEC-EXP/GAIN", s_regs_aec},
    {"AE-TARGET",    s_regs_ae_target},
    {"BANDING",      s_regs_banding},
    {"AWB-GAIN",     s_regs_awb_dyn},
    {"AWB-LIMIT",    s_regs_awb_lim},
    {"CCM",          s_regs_ccm},
    {"SDE",          s_regs_sde},
    {"SHARP/DNS",    s_regs_sharp},
    {"BLC",          s_regs_blc},
    {"ISP-MISC",     s_regs_misc},
};

#define ISP_GROUP_NUM (sizeof(s_isp_reg_groups) / sizeof(s_isp_reg_groups[0]))

/* ---------------------------------------------------------------------------
 * 读取与打印
 * ------------------------------------------------------------------------- */
typedef struct {
    uint16_t addr;
    uint8_t val;
    bool ok;
} isp_reg_reading_t;

static isp_reg_reading_t s_readings[ISP_DUMP_MAX_REGS];
static size_t s_reading_count;
static portMUX_TYPE s_dump_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_dump_running;
static volatile int s_pending_stage = -1;   /* 待执行阶段，-1 = 无 */

static void isp_line_append(char *line, size_t size, const char *fmt, ...)
{
    const size_t used = strlen(line);

    if (used >= size - 1) {
        return;
    }

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + used, size - used, fmt, ap);
    va_end(ap);
}

/* 通过 ESP_CAM_SENSOR_IOC_G_REG 读回一个 8bit 寄存器。
 * esp_video 仅在 ctrl_class = V4L2_CTRL_CLASS_ESP_CAM_IOCTL 时使用 p_u8/size
 * 字段，其余字段被忽略。 */
static esp_err_t isp_reg_read(int fd, uint16_t addr, uint8_t *val)
{
    esp_cam_sensor_reg_val_t reg_val = {
        .regaddr = addr,
        .value = 0,
    };
    struct v4l2_ext_control control;
    struct v4l2_ext_controls controls;

    memset(&control, 0, sizeof(control));
    memset(&controls, 0, sizeof(controls));
    control.id = ESP_CAM_SENSOR_IOC_G_REG;
    control.p_u8 = (uint8_t *)&reg_val;
    control.size = sizeof(reg_val);

    controls.ctrl_class = V4L2_CTRL_CLASS_ESP_CAM_IOCTL;
    controls.count = 1;
    controls.controls = &control;

    if (ioctl(fd, VIDIOC_G_EXT_CTRLS, &controls) != 0) {
        return ESP_FAIL;
    }

    *val = (uint8_t)reg_val.value;
    return ESP_OK;
}

static bool isp_reading_lookup(uint16_t addr, uint8_t *val)
{
    for (size_t i = 0; i < s_reading_count; i++) {
        if (s_readings[i].addr == addr && s_readings[i].ok) {
            *val = s_readings[i].val;
            return true;
        }
    }
    return false;
}

static void isp_dump_print_header(int fd, factory_isp_dump_stage_t stage)
{
    static const char *stage_name[] = {"INIT", "STREAMING", "ON-DEMAND"};
    esp_cam_sensor_id_t id;
    struct v4l2_ext_control control;
    struct v4l2_ext_controls controls;
    struct v4l2_format fmt;

    ESP_LOGI(TAG, "=================== OV3660 ISP DUMP [%s] ===================",
             stage_name[(int)stage]);
    ESP_LOGI(TAG, "cfg: dev=%s xclk=20MHz sccb=10kHz max_regs=%d groups=%d",
             ESP_VIDEO_DVP_DEVICE_NAME, ISP_DUMP_MAX_REGS, (int)ISP_GROUP_NUM);

    memset(&id, 0, sizeof(id));
    memset(&control, 0, sizeof(control));
    memset(&controls, 0, sizeof(controls));
    control.id = ESP_CAM_SENSOR_IOC_G_CHIP_ID;
    control.p_u8 = (uint8_t *)&id;
    control.size = sizeof(id);
    controls.ctrl_class = V4L2_CTRL_CLASS_ESP_CAM_IOCTL;
    controls.count = 1;
    controls.controls = &control;
    if (ioctl(fd, VIDIOC_G_EXT_CTRLS, &controls) != 0) {
        ESP_LOGW(TAG, "read chip id failed");
    } else {
        ESP_LOGI(TAG, "chip id: MID=0x%02x%02x PID=0x%04x VER=0x%02x (expect PID=0x3660)",
                 id.midh, id.midl, id.pid, id.ver);
    }

    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_G_FMT, &fmt) != 0) {
        ESP_LOGW(TAG, "read current v4l2 format failed");
    } else {
        ESP_LOGI(TAG, "v4l2: " V4L2_FMT_STR " %" PRIu32 "x%" PRIu32 " bytesperline=%" PRIu32,
                 V4L2_FMT_STR_ARG(fmt.fmt.pix.pixelformat),
                 fmt.fmt.pix.width, fmt.fmt.pix.height, fmt.fmt.pix.bytesperline);
    }
}

/* 逐组读取寄存器并打印，同时缓存到 s_readings[] 供解码/粘贴表复用 */
static void isp_dump_read_and_print(int fd)
{
    char line[ISP_DUMP_LINE_MAX];

    s_reading_count = 0;
    for (size_t g = 0; g < ISP_GROUP_NUM; g++) {
        const isp_reg_desc_t *regs = s_isp_reg_groups[g].regs;
        int in_line = 0;

        line[0] = '\0';
        for (size_t i = 0; regs[i].name != NULL; i++) {
            uint8_t val = 0;
            const esp_err_t err = isp_reg_read(fd, regs[i].addr, &val);

            if (s_reading_count < ISP_DUMP_MAX_REGS) {
                s_readings[s_reading_count].addr = regs[i].addr;
                s_readings[s_reading_count].val = val;
                s_readings[s_reading_count].ok = (err == ESP_OK);
                s_reading_count++;
            }

            if (err == ESP_OK) {
                isp_line_append(line, sizeof(line), "0x%04x=0x%02x ", regs[i].addr, val);
            } else {
                /* 只写寄存器（WO）或该地址不可读时读回失败 */
                isp_line_append(line, sizeof(line), "0x%04x=-- ", regs[i].addr);
            }

            if (++in_line == ISP_DUMP_REGS_PER_LINE) {
                ESP_LOGI(TAG, "[%-11s] %s", s_isp_reg_groups[g].title, line);
                line[0] = '\0';
                in_line = 0;
            }
        }
        if (in_line > 0) {
            ESP_LOGI(TAG, "[%-11s] %s", s_isp_reg_groups[g].title, line);
        }
    }

    ESP_LOGI(TAG, "read %u registers (%d slots), \"--\" = 读失败/只写寄存器",
             (unsigned)s_reading_count, ISP_DUMP_MAX_REGS);
}

static const char *isp_in_format_name(uint8_t val)
{
    /* 0x501f bit[2:0]，见 ov3660_regs.h 中 FORMAT_CTRL 的注释 */
    switch (val & 0x07) {
    case 0x0:
        return "YUV422";
    case 0x1:
        return "RGB";
    case 0x2:
        return "Dither";
    case 0x3:
        return "RAW(after DPC)";
    case 0x5:
        return "RAW(after CIP)";
    default:
        return "reserved";
    }
}

static const char *isp_out_format_name(uint8_t val)
{
    /* 0x4300 取值取自 ov3660_settings.h 的 ov3660_settings_fmt_* 宏 */
    switch (val) {
    case 0x00:
        return "RAW";
    case 0x10:
        return "grayscale";
    case 0x30:
        return "YUV422/YUYV";
    case 0x61:
        return "RGB565(BE)";
    default:
        return "other";
    }
}

static void isp_dump_print_decode(void)
{
    uint8_t v_501f = 0, v_4300 = 0, v_5001 = 0, v_3503 = 0, v_3406 = 0;
    uint8_t v_out_h = 0, v_out_l = 0, v_tot_h = 0, v_tot_l = 0;
    uint8_t v_tc20 = 0, v_tc21 = 0, v_pclk_ratio = 0, v_vfifo = 0;
    uint8_t v_exph = 0, v_expm = 0, v_expl = 0, v_gain_i = 0, v_gain_f = 0;

    if (isp_reading_lookup(0x501f, &v_501f) && isp_reading_lookup(0x4300, &v_4300)) {
        const bool has_sde = isp_reading_lookup(0x5001, &v_5001);

        ESP_LOGI(TAG, "decode: isp_in=0x%02x(%s) dvp_out=0x%02x(%s) isp_ctrl01=0x%02x%s",
                 v_501f, isp_in_format_name(v_501f), v_4300, isp_out_format_name(v_4300),
                 has_sde ? v_5001 : 0x00,
                 (has_sde && v_5001 == 0x83) ? " (仓库默认值: color matrix + awb + sde 开启)" : "");
    }

    if (isp_reading_lookup(0x3808, &v_out_h) && isp_reading_lookup(0x3809, &v_out_l) &&
            isp_reading_lookup(0x380a, &v_tot_h) && isp_reading_lookup(0x380b, &v_tot_l)) {
        const uint32_t x_out = ((uint32_t)(v_out_h & 0x0f) << 8) | v_out_l;
        const uint32_t y_out = ((uint32_t)(v_tot_h & 0x07) << 8) | v_tot_l;

        ESP_LOGI(TAG, "decode: DVP output %" PRIu32 "x%" PRIu32 " (0x3808..0x380b)", x_out, y_out);
    }

    if (isp_reading_lookup(0x380c, &v_out_h) && isp_reading_lookup(0x380d, &v_out_l) &&
            isp_reading_lookup(0x380e, &v_tot_h) && isp_reading_lookup(0x380f, &v_tot_l)) {
        const uint32_t hts = ((uint32_t)(v_out_h & 0x0f) << 8) | v_out_l;
        const uint32_t vts = ((uint32_t)v_tot_h << 8) | v_tot_l;

        ESP_LOGI(TAG, "decode: HTS=%" PRIu32 " VTS=%" PRIu32 " (行时间/帧率由 PLL 与 HTS/VTS 决定)",
                 hts, vts);
    }

    if (isp_reading_lookup(0x3820, &v_tc20) && isp_reading_lookup(0x3821, &v_tc21)) {
        ESP_LOGI(TAG, "decode: vflip=%u hmirror=%u vbin=%u hbin=%u compression=%u (0x3820/0x3821)",
                 (unsigned)((v_tc20 >> 1) & 0x03), (unsigned)((v_tc21 >> 1) & 0x03),
                 (unsigned)(v_tc20 & 0x01), (unsigned)(v_tc21 & 0x01),
                 (unsigned)((v_tc21 >> 5) & 0x01));

        if (isp_reading_lookup(0x3824, &v_pclk_ratio) && isp_reading_lookup(0x460c, &v_vfifo)) {
            ESP_LOGI(TAG, "decode: pclk_ratio=0x%02x vfifo_pclk_manual=%u (0x3824 / 0x460c bit1)",
                     v_pclk_ratio, (unsigned)((v_vfifo >> 1) & 0x01));
        }
    }

    if (isp_reading_lookup(0x3503, &v_3503) && isp_reading_lookup(0x3500, &v_exph) &&
            isp_reading_lookup(0x3501, &v_expm) && isp_reading_lookup(0x3502, &v_expl)) {
        const uint32_t exp_raw = ((uint32_t)(v_exph & 0x0f) << 16) |
                                 ((uint32_t)v_expm << 8) | v_expl;

        ESP_LOGI(TAG, "decode: aec_manual=%u agc_manual=%u (0x3503) exp_raw=0x%05" PRIx32
                 " = %" PRIu32 " lines (1 LSB = 1/16 line)",
                 (unsigned)(v_3503 & 0x01), (unsigned)((v_3503 >> 1) & 0x01), exp_raw, exp_raw / 16);
    }

    if (isp_reading_lookup(0x3508, &v_gain_i) && isp_reading_lookup(0x3509, &v_gain_f)) {
        ESP_LOGI(TAG, "decode: agc_gain int=0x%02x frac=0x%02x (倍率 = int + frac/16, 见 datasheet)",
                 v_gain_i, v_gain_f);
    }

    if (isp_reading_lookup(0x3406, &v_3406)) {
        uint8_t r_h = 0, r_l = 0, g_h = 0, g_l = 0, b_h = 0, b_l = 0;

        isp_reading_lookup(0x3400, &r_h);
        isp_reading_lookup(0x3401, &r_l);
        isp_reading_lookup(0x3402, &g_h);
        isp_reading_lookup(0x3403, &g_l);
        isp_reading_lookup(0x3404, &b_h);
        isp_reading_lookup(0x3405, &b_l);
        ESP_LOGI(TAG, "decode: awb_manual=%u (0x3406) R=0x%03x G=0x%03x B=0x%03x "
                 "(12bit, 0x3400..0x3405)",
                 (unsigned)(v_3406 & 0x01), ((unsigned)r_h << 8) | r_l,
                 ((unsigned)g_h << 8) | g_l, ((unsigned)b_h << 8) | b_l);
    }

    ESP_LOGI(TAG, "note: AEC/AWB 寄存器(0x3500-0x3503/0x3508/0x3509/0x3400-0x3406/0x3a0x)"
             "由 sensor 内部实时更新, 移植请以 [INIT] 快照为准, [STREAMING] 用于与别家模组比对");
}

/* 输出可直接粘贴的寄存器表（顺序与 s_readings[] 一致，即按组顺序）*/
static void isp_dump_print_paste_table(void)
{
    char line[ISP_DUMP_LINE_MAX];
    size_t idx = 0;

    ESP_LOGI(TAG, "---- paste table (每行 %d 个, 可直接粘到别家 OV3660 初始化表) ----",
             ISP_DUMP_PASTE_PER_LINE);
    for (size_t g = 0; g < ISP_GROUP_NUM; g++) {
        const isp_reg_desc_t *regs = s_isp_reg_groups[g].regs;
        int in_line = 0;

        ESP_LOGI(TAG, "/* [%u/%u] %s */", (unsigned)(g + 1), (unsigned)ISP_GROUP_NUM,
                 s_isp_reg_groups[g].title);

        line[0] = '\0';
        for (size_t i = 0; regs[i].name != NULL; i++, idx++) {
            if (idx >= s_reading_count) {
                break;
            }

            isp_line_append(line, sizeof(line), "{0x%04x, 0x%02x}, ",
                            s_readings[idx].addr, s_readings[idx].val);

            if (++in_line == ISP_DUMP_PASTE_PER_LINE) {
                ESP_LOGI(TAG, "%s", line);
                line[0] = '\0';
                in_line = 0;
            }
        }
        if (in_line > 0) {
            ESP_LOGI(TAG, "%s", line);
        }
    }
    ESP_LOGI(TAG, "---- paste table end ----");
}

static void isp_dump_run(factory_isp_dump_stage_t stage)
{
    const int fd = open(ESP_VIDEO_DVP_DEVICE_NAME, O_RDWR);

    if (fd < 0) {
        ESP_LOGE(TAG, "open %s failed (errno=%d)", ESP_VIDEO_DVP_DEVICE_NAME, errno);
        return;
    }

    isp_dump_print_header(fd, stage);
    isp_dump_read_and_print(fd);
    isp_dump_print_decode();
    isp_dump_print_paste_table();

    close(fd);
}

static void isp_dump_task(void *arg)
{
    factory_isp_dump_stage_t stage = (factory_isp_dump_stage_t)(intptr_t)arg;

    /* 串行执行：INIT/STREAMING 两次请求可能只间隔几十毫秒，未通过队列丢弃，
     * 而是排队到下一次循环执行（本模块最多缓冲 1 个待执行请求）。 */
    while (true) {
        isp_dump_run(stage);

        portENTER_CRITICAL(&s_dump_mux);
        if (s_pending_stage >= 0) {
            stage = (factory_isp_dump_stage_t)s_pending_stage;
            s_pending_stage = -1;
            portEXIT_CRITICAL(&s_dump_mux);
            continue;
        }
        s_dump_running = false;
        portEXIT_CRITICAL(&s_dump_mux);
        break;
    }

    vTaskDelete(NULL);
}

void factory_isp_dump_log(factory_isp_dump_stage_t stage)
{
    bool busy;

    portENTER_CRITICAL(&s_dump_mux);
    busy = s_dump_running;
    if (busy) {
        if (s_pending_stage < 0) {
            s_pending_stage = (int)stage;
        }
    } else {
        s_dump_running = true;
    }
    portEXIT_CRITICAL(&s_dump_mux);

    if (busy) {
        ESP_LOGI(TAG, "ISP dump busy, request [%s] queued",
                 (stage == FACTORY_ISP_DUMP_STAGE_INIT) ? "INIT" :
                 (stage == FACTORY_ISP_DUMP_STAGE_STREAMING) ? "STREAMING" : "ON-DEMAND");
        return;
    }

    /* 独立任务执行, 避免阻塞 LVGL 线程 / camera task (SCCB 10kHz, 整表约 0.4~0.6s) */
    if (xTaskCreate(isp_dump_task, "isp_dump", ISP_DUMP_TASK_STACK, (void *)(intptr_t)stage,
                    ISP_DUMP_TASK_PRIORITY, NULL) != pdPASS) {
        portENTER_CRITICAL(&s_dump_mux);
        s_dump_running = false;
        portEXIT_CRITICAL(&s_dump_mux);
        ESP_LOGE(TAG, "create ISP dump task failed");
        return;
    }

    ESP_LOGI(TAG, "ISP dump [%s] scheduled",
             (stage == FACTORY_ISP_DUMP_STAGE_INIT) ? "INIT" :
             (stage == FACTORY_ISP_DUMP_STAGE_STREAMING) ? "STREAMING" : "ON-DEMAND");
}

#else

void factory_isp_dump_log(factory_isp_dump_stage_t stage)
{
    (void)stage;
}

#endif /* FACTORY_ISP_DUMP_ENABLE */
