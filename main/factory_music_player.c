/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * MP3 music player using minimp3 and esp_codec_dev
 */

#include "factory_music_player.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_lv_adapter.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "hal/i2s_types.h"
#include "sdkconfig.h"

/* minimp3 - single header MP3 decoder, public domain */
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#include "minimp3.h"

static const char *TAG = "music_player";

#define MUSIC_READ_CHUNK_BYTES   (32 * 1024)   /* streaming read buffer (PSRAM, 64B aligned) */
#define MUSIC_SAMPLE_RATE        MUSIC_DEFAULT_SAMPLE_RATE  /* system default (48 kHz) */
#define MUSIC_BITS_PER_SAMPLE    16
#define MUSIC_CHANNELS           2
/* Files at/above this rate play at their native rate without resampling (avoids
 * per-frame CPU overhead that can cause underruns on large files). Only low-rate
 * / mono streams are resampled/expanded to 48 kHz stereo. */
#define MUSIC_RESAMPLE_THRESHOLD (32000)
/* fopen/fread -> VFS -> FATFS -> SDMMC uses a deep call chain on RISC-V.
 * 8 KB was measured to overflow, so keep a comfortable margin.
 * NOTE: xTaskCreateStatic() usStackDepth is in WORDS (x4 bytes). */
#define MUSIC_TASK_STACK_BYTES   (24 * 1024)
#define MUSIC_TASK_STACK_WORDS   (MUSIC_TASK_STACK_BYTES / sizeof(StackType_t))
#define MUSIC_TASK_PRIORITY      7
#define MUSIC_TASK_CORE          1
/* Abort if the internal (DRAM) heap falls below this before opening a file,
 * otherwise libc/fatfs allocations (FILE locks etc.) can fail hard. */
#define MUSIC_MIN_INTERNAL_HEAP  (16 * 1024)

/* CJK font file on the SD card used to render Chinese song names.
 * Download a free font such as Noto Sans SC / Source Han Sans and copy the
 * OTF/TTF to the SD card root with this exact name. */
#define MUSIC_CN_FONT_PATH       "/sdcard/NotoSansCJKsc-Regular.otf"
#define MUSIC_CN_FONT_SIZE       14

/*
 * minimp3 usage:
 *   mp3dec_t      dec;
 *   mp3dec_frame_info_t info;
 *   short pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
 *   int samples = mp3dec_decode_frame(&dec, mp3_data, mp3_bytes, pcm, &info);
 *   samples = number of samples per channel
 *   info.frame_bytes = bytes consumed from mp3_data
 *   info.channels, info.hz, info.layer, info.bitrate_kbps
 */

/* ---- LVGL Color constants ---- */
#define COLOR_BG        lv_color_hex(0x0A1628)
#define COLOR_PANEL     lv_color_hex(0x14223A)
#define COLOR_ACCENT    lv_color_hex(0x0FB6D1)
#define COLOR_TEXT      lv_color_hex(0xE0EEF9)
#define COLOR_MUTED     lv_color_hex(0x6B8BA4)
#define COLOR_SURFACE   lv_color_hex(0x1A3050)
#define COLOR_PLAY      lv_color_hex(0x2ECC71)
#define COLOR_STOP      lv_color_hex(0xE74C3C)

/* ---- Buffered/streaming helpers ---- */

/**
 * @brief Allocate a PSRAM buffer aligned to 64 bytes.
 *
 * SDMMC can DMA directly into PSRAM on this target, but the host driver only
 * accepts a buffer whose address is cache-line (64B) aligned. An unaligned
 * buffer would force the driver to allocate an internal-RAM bounce buffer,
 * which can fail when internal RAM is scarce.
 *
 * @param size     Requested usable size (must be a multiple of 64 for DMA).
 * @param raw_ret  Receives the original allocation pointer (for free()).
 * @return Aligned pointer, or NULL on failure.
 */
static uint8_t *alloc_aligned_psram(size_t size, uint8_t **raw_ret)
{
    uint8_t *raw = heap_caps_malloc(size + 63, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raw) {
        return NULL;
    }
    uintptr_t aligned = ((uintptr_t)raw + 63) & ~(uintptr_t)63;
    *raw_ret = raw;
    return (uint8_t *)aligned;
}

/**
 * @brief Drop the first `consumed` bytes of a streaming buffer.
 */
static void buf_consume(uint8_t *buf, size_t *len, size_t consumed)
{
    if (consumed >= *len) {
        *len = 0;
        return;
    }
    memmove(buf, buf + consumed, *len - consumed);
    *len -= consumed;
}

/**
 * @brief Keep the sample rate but ensure stereo output: mono frames are expanded
 *        (L=R), stereo frames are copied as-is.
 *
 * @param in      Decoded interleaved PCM (16-bit).
 * @param in_samp Samples per channel.
 * @param in_ch   Input channels (1 or 2).
 * @param out     Output buffer (stereo interleaved).
 * @param out_cap Output capacity in samples per channel.
 * @return Output samples per channel.
 */
static size_t pcm_to_stereo(const short *in, size_t in_samp, int in_ch,
                            short *out, size_t out_cap)
{
    if (in_samp > out_cap) {
        in_samp = out_cap;
    }
    if (in_ch == 2) {
        memcpy(out, in, in_samp * 2 * sizeof(short));
    } else {
        for (size_t i = 0; i < in_samp; i++) {
            out[i * 2] = out[i * 2 + 1] = in[i];
        }
    }
    return in_samp;
}

/**
 * @brief Convert decoded PCM (any sample rate / channels) to a uniform
 *        48 kHz stereo stream using linear interpolation + mono->stereo
 *        expansion. This keeps the I2S/ES8389 always in a verified 48 kHz
 *        stereo configuration (mono or low-rate streams otherwise risk noise).
 *
 * @param in      Decoded interleaved PCM (16-bit).
 * @param in_samp Samples per channel.
 * @param in_rate Input sample rate in Hz.
 * @param in_ch   Input channels (1 or 2).
 * @param out     Output buffer (48 kHz stereo interleaved).
 * @param out_cap Output capacity in samples per channel.
 * @return Output samples per channel.
 */
static size_t pcm_to_48k_stereo(const short *in, size_t in_samp, int in_rate, int in_ch,
                                short *out, size_t out_cap)
{
    const int out_rate = MUSIC_SAMPLE_RATE;   /* 48000 */
    if (in_rate <= 0 || in_samp == 0 || in_ch < 1 || in_ch > 2) {
        return 0;
    }

    size_t out_samp = (in_samp * (uint32_t)out_rate) / (uint32_t)in_rate;
    if (out_samp == 0) out_samp = 1;
    if (out_samp > out_cap) out_samp = out_cap;

    if (in_rate == out_rate) {
        /* Same rate: expand mono -> stereo, or copy stereo as-is. */
        if (in_ch == 2) {
            memcpy(out, in, in_samp * 2 * sizeof(short));
        } else {
            for (size_t i = 0; i < in_samp; i++) {
                out[i * 2] = out[i * 2 + 1] = in[i];
            }
        }
        return out_samp;
    }

    /* Linear interpolation with fixed-point (Q16) source position. */
    uint32_t step = ((uint32_t)in_rate << 16) / (uint32_t)out_rate;
    if (step == 0) step = 1;
    uint32_t pos = 0;
    for (size_t i = 0; i < out_samp; i++) {
        size_t idx = pos >> 16;
        uint32_t frac = pos & 0xFFFF;
        size_t idx1 = idx + 1;
        if (idx1 >= in_samp) {
            idx1 = in_samp - 1;
            frac = 0;
        }
        for (int ch = 0; ch < 2; ch++) {
            int32_t v0 = (in_ch == 2) ? in[idx * 2 + ch] : in[idx];
            int32_t v1 = (in_ch == 2) ? in[idx1 * 2 + ch] : in[idx1];
            int32_t v = v0 + (((v1 - v0) * (int32_t)frac) >> 16);
            if (v < -32768) v = -32768;
            if (v > 32767) v = 32767;
            out[i * 2 + ch] = (short)v;
        }
        pos += step;
    }
    return out_samp;
}

/* ---- SD Card Scanner ---- */

esp_err_t factory_music_player_scan(factory_music_player_t *player)
{
    ESP_RETURN_ON_FALSE(player, ESP_ERR_INVALID_ARG, TAG, "null player");

    DIR *dir = opendir(MP3_SCAN_PATH);
    if (!dir) {
        ESP_LOGE(TAG, "Cannot open root directory");
        return ESP_FAIL;
    }

    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && count < MP3_MAX_FILES) {
        /* Check .mp3 suffix (case-insensitive check) */
        const char *name = entry->d_name;
        size_t len = strlen(name);
        if (len < 5) continue;
        const char *ext = name + len - 4;
        if (ext[0] == '.' &&
            (ext[1] == 'm' || ext[1] == 'M') &&
            (ext[2] == 'p' || ext[2] == 'P') &&
            (ext[3] == '3' || ext[3] == '3')) {

            /* Build full path for stat */
            char fullpath[MP3_FILE_NAME_MAX + 16];
            snprintf(fullpath, sizeof(fullpath), "%s/%s", MP3_SCAN_PATH, name);

            struct stat st;
            if (stat(fullpath, &st) == 0 && S_ISREG(st.st_mode)) {
                strlcpy(player->file_list[count].name, name, MP3_FILE_NAME_MAX);
                player->file_list[count].size = st.st_size;
                ESP_LOGI(TAG, "Found MP3 [%d]: %s (%zu bytes)", count, name, st.st_size);
                count++;
            }
        }
    }
    closedir(dir);

    player->file_count = count;
    ESP_LOGI(TAG, "Scan complete: %d MP3 files found", count);
    return ESP_OK;
}

/* ---- Decode & Playback Task ---- */

static void music_player_task(void *arg)
{
    factory_music_player_t *player = (factory_music_player_t *)arg;

    /*
     * mp3dec_t is huge (~2500 bytes internal arrays), allocate on heap.
     * frame_info is small but allocate together for consistency.
     * Both go to PSRAM to avoid exhausting internal DRAM.
     */
    mp3dec_t *decoder = (mp3dec_t *)heap_caps_malloc(sizeof(mp3dec_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mp3dec_frame_info_t *frame_info = (mp3dec_frame_info_t *)heap_caps_malloc(
        sizeof(mp3dec_frame_info_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!decoder || !frame_info) {
        ESP_LOGE(TAG, "Failed to allocate decoder/frame_info");
        free(decoder);
        free(frame_info);
        vTaskDelete(NULL);
        return;
    }

    short *pcm_buf = (short *)heap_caps_malloc(
        MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(short),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm_buf) {
        ESP_LOGE(TAG, "Failed to allocate PCM buffer");
        free(decoder);
        free(frame_info);
        vTaskDelete(NULL);
        return;
    }

    /* Resampled/stereo-expanded PCM buffer: always feed the codec a uniform
     * 48 kHz stereo stream so the I2S/ES8389 never sees odd mono/low-rate
     * configurations (which can produce noise). Capacity is generous: up to
     * 4x upsampling (12/16 kHz -> 48 kHz) of the largest frame. */
    const size_t pcm48_cap = MINIMP3_MAX_SAMPLES_PER_FRAME * 4;   /* per channel */
    short *pcm_48k = (short *)heap_caps_malloc(
        pcm48_cap * 2 * sizeof(short),   /* stereo */
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm_48k) {
        ESP_LOGE(TAG, "Failed to allocate 48k PCM buffer");
        free(decoder);
        free(frame_info);
        free(pcm_buf);
        vTaskDelete(NULL);
        return;
    }

    /* Streaming read buffer in PSRAM, 64-byte aligned so the SDMMC driver can
     * DMA directly into it without an internal-RAM bounce buffer. */
    uint8_t *raw_buf = NULL;
    uint8_t *rdbuf = alloc_aligned_psram(MUSIC_READ_CHUNK_BYTES, &raw_buf);
    if (!rdbuf) {
        ESP_LOGE(TAG, "Failed to allocate %d bytes read buffer from PSRAM", MUSIC_READ_CHUNK_BYTES);
        free(decoder);
        free(frame_info);
        free(pcm_buf);
        vTaskDelete(NULL);
        return;
    }
    size_t rd_len = 0;

    while (1) {
        xSemaphoreTake(player->lock, portMAX_DELAY);
        bool stop = player->stop_requested;

        factory_music_player_state_t state = player->state;
        int current_index = player->current_index;
        int volume = player->volume;
        xSemaphoreGive(player->lock);

        if (stop || state != MUSIC_PLAYER_STATE_PLAYING) {
            /* Idle loop */
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        /* Build file path */
        char filepath[MP3_FILE_NAME_MAX + 16];
        snprintf(filepath, sizeof(filepath), "%s/%s", MP3_SCAN_PATH, player->file_list[current_index].name);

        ESP_LOGI(TAG, "Loading file: %s", filepath);

        /* libc/fatfs allocate small objects from internal RAM when opening files
         * (FILE structure, locks, FATFS sector buffers). If DRAM is exhausted,
         * fopen() itself can abort(), so log a warning ahead of time. */
        size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        if (free_internal < MUSIC_MIN_INTERNAL_HEAP) {
            ESP_LOGW(TAG, "Internal RAM is low (%zu bytes free < %d); file open may fail",
                     free_internal, MUSIC_MIN_INTERNAL_HEAP);
        }

        FILE *f = fopen(filepath, "rb");
        if (!f) {
            ESP_LOGE(TAG, "Failed to open: %s", filepath);
            xSemaphoreTake(player->lock, portMAX_DELAY);
            player->state = MUSIC_PLAYER_STATE_ERROR;
            xSemaphoreGive(player->lock);
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        /* Initialize MP3 decoder */
        mp3dec_init(decoder);
        rd_len = 0;
        bool eof = false;
        bool codec_configured = false;
        bool decode_error = false;
        bool resample = false;      /* set on the first valid frame */
        size_t played_bytes = 0;

        /* Decode loop: stream the file through a small aligned buffer */
        while (1) {
            /* Check stop/pause */
            xSemaphoreTake(player->lock, portMAX_DELAY);
            bool local_stop = player->stop_requested;
            bool local_pause = player->pause_requested;
            xSemaphoreGive(player->lock);

            if (local_stop) {
                ESP_LOGI(TAG, "Playback stopped by user");
                break;
            }

            if (local_pause) {
                /* Pause: wait until unpaused or stopped */
                while (1) {
                    vTaskDelay(pdMS_TO_TICKS(50));
                    xSemaphoreTake(player->lock, portMAX_DELAY);
                    bool still_paused = player->pause_requested;
                    bool was_stopped = player->stop_requested;
                    xSemaphoreGive(player->lock);
                    if (was_stopped) goto playback_end;
                    if (!still_paused) break;
                }
            }

            /* Top-up the streaming read buffer until EOF is reached. When the
             * final (short) fread returns, keep decoding the buffered remainder
             * instead of dropping it (files smaller than the buffer must still
             * be decoded). */
            if (!eof && rd_len < MUSIC_READ_CHUNK_BYTES) {
                size_t need = MUSIC_READ_CHUNK_BYTES - rd_len;
                size_t got = fread(rdbuf + rd_len, 1, need, f);
                rd_len += got;
                if (got < need) {
                    eof = true;
                }
            }

            /* All buffered data consumed and file is at EOF -> song finished */
            if (rd_len == 0) {
                ESP_LOGI(TAG, "End of file reached");
                break;
            }

            /* Decode one MP3 frame */
            int samples = mp3dec_decode_frame(decoder, rdbuf, (int)rd_len, pcm_buf, frame_info);

            if (samples == 0) {
                /* Skip frame (maybe ID3 tag or invalid data) */
                size_t skip = (frame_info->frame_bytes > 0) ? (size_t)frame_info->frame_bytes : 1;
                buf_consume(rdbuf, &rd_len, skip);
                played_bytes += skip;
                continue;
            }

            /* First valid frame: decide the output format.
             *  - Normal/large files (>= 32 kHz) play at their native rate,
             *    no resampling (avoids per-frame CPU overhead / underruns).
             *  - Low-rate or mono streams are resampled/expanded to 48 kHz
             *    stereo to keep the I2S/ES8389 in a verified configuration. */
            if (!codec_configured) {
                resample = (frame_info->hz < MUSIC_RESAMPLE_THRESHOLD);
                int out_rate = resample ? MUSIC_SAMPLE_RATE : frame_info->hz;

                esp_codec_dev_sample_info_t sample_info = {
                    .sample_rate = out_rate,
                    .bits_per_sample = MUSIC_BITS_PER_SAMPLE,
                    .channel = MUSIC_CHANNELS,
                    .channel_mask = 0,
                };
                esp_codec_dev_close(player->mic);
                esp_codec_dev_close(player->speaker);
                int ret = esp_codec_dev_open(player->speaker, &sample_info);
                if (ret != ESP_CODEC_DEV_OK) {
                    ESP_LOGE(TAG, "Speaker open failed (%d), rate=%d", ret, out_rate);
                    decode_error = true;
                    break;
                }
                esp_codec_dev_set_out_vol(player->speaker, volume);
                xSemaphoreTake(player->lock, portMAX_DELAY);
                player->sample_rate = out_rate;
                xSemaphoreGive(player->lock);
                codec_configured = true;
                ESP_LOGI(TAG, "Speaker configured: %d Hz, %d ch%s", out_rate, MUSIC_CHANNELS,
                         resample ? " (resampled)" : "");
            }

            /* Consume this frame from the streaming buffer */
            size_t consumed = (frame_info->frame_bytes > 0) ? (size_t)frame_info->frame_bytes : 1;
            buf_consume(rdbuf, &rd_len, consumed);
            played_bytes += consumed;

            /* Convert the decoded PCM: either keep the native rate (just ensure
             * stereo) or resample to 48 kHz stereo for low-rate streams. */
            size_t out_samp;
            if (resample) {
                out_samp = pcm_to_48k_stereo(pcm_buf, samples, frame_info->hz,
                                             frame_info->channels, pcm_48k, pcm48_cap);
            } else {
                out_samp = pcm_to_stereo(pcm_buf, samples, frame_info->channels,
                                         pcm_48k, pcm48_cap);
            }
            if (out_samp == 0) {
                continue;
            }

            /* Write PCM data to speaker */
            int pcm_bytes = (int)(out_samp * MUSIC_CHANNELS * sizeof(short));
            int written = esp_codec_dev_write(player->speaker, pcm_48k, pcm_bytes);
            if (written < 0) {
                ESP_LOGE(TAG, "Speaker write error: %d", written);
                decode_error = true;
                break;
            }

            xSemaphoreTake(player->lock, portMAX_DELAY);
            player->played_bytes = played_bytes;
            xSemaphoreGive(player->lock);
        }

playback_end:
        fclose(f);

        /* Restore codec to the default 48 kHz configuration used by the rest
         * of the system (factory audio record/playback). */
        esp_codec_dev_close(player->speaker);
        esp_codec_dev_sample_info_t default_info = {
            .sample_rate = MUSIC_SAMPLE_RATE,
            .bits_per_sample = MUSIC_BITS_PER_SAMPLE,
            .channel = MUSIC_CHANNELS,
            .channel_mask = 0,
        };
        esp_codec_dev_open(player->speaker, &default_info);
        esp_codec_dev_open(player->mic, &default_info);
        esp_codec_dev_set_out_vol(player->speaker, volume);

        /* Auto-advance to next track if not stopped */
        xSemaphoreTake(player->lock, portMAX_DELAY);
        player->played_bytes = 0;
        if (decode_error) {
            player->state = MUSIC_PLAYER_STATE_ERROR;
        } else if (!player->stop_requested) {
            /* Move the selection to the next track but STOP after each song
             * (user manually starts playback again). */
            int next = player->current_index + 1;
            if (next >= player->file_count) {
                next = 0;
            }
            player->current_index = next;
            player->state = MUSIC_PLAYER_STATE_IDLE;
        } else {
            player->state = MUSIC_PLAYER_STATE_IDLE;
            player->stop_requested = false;
        }
        xSemaphoreGive(player->lock);
    }

    /* Never reached, but free buffers for correctness */
    free(raw_buf);
    free(pcm_48k);
    free(pcm_buf);
    free(decoder);
    free(frame_info);
}

/* ---- Public API ---- */

/**
 * @brief Load a CJK font (from the SD card) for rendering Chinese song names.
 * Called once during init. Falls back gracefully (cn_font stays NULL) if the
 * font file is missing or FreeType is disabled.
 */
static void music_load_cn_font(factory_music_player_t *player)
{
#if CONFIG_ESP_LVGL_ADAPTER_ENABLE_FREETYPE
    /* Verify the font file exists on the SD card before asking FreeType to open
     * it. FreeType uses the standard C file API (LV_FREETYPE_USE_LVGL_PORT is
     * disabled), so the VFS path "/sdcard/..." works directly. */
    FILE *probe = fopen(MUSIC_CN_FONT_PATH, "rb");
    if (!probe) {
        ESP_LOGW(TAG, "CJK font file NOT found: %s (copy a Chinese TTF/OTF to the SD card root and rename it to this name)",
                 MUSIC_CN_FONT_PATH);
        player->cn_font = NULL;
        return;
    }
    fclose(probe);
    ESP_LOGI(TAG, "CJK font file found: %s", MUSIC_CN_FONT_PATH);

    esp_lv_adapter_ft_font_config_t fc = ESP_LV_ADAPTER_FT_FONT_FILE_CONFIG(
        MUSIC_CN_FONT_PATH, MUSIC_CN_FONT_SIZE, ESP_LV_ADAPTER_FT_FONT_STYLE_NORMAL);
    esp_lv_adapter_ft_font_handle_t ft_handle = NULL;
    esp_err_t ret = esp_lv_adapter_ft_font_init(&fc, &ft_handle);
    if (ret == ESP_OK && ft_handle) {
        player->cn_font = esp_lv_adapter_ft_font_get(ft_handle);
        if (player->cn_font) {
            ESP_LOGI(TAG, "Loaded CJK font from %s", MUSIC_CN_FONT_PATH);
            return;
        }
    }
    player->cn_font = NULL;
    ESP_LOGW(TAG, "CJK font init failed from %s (%s)", MUSIC_CN_FONT_PATH, esp_err_to_name(ret));
#else
    (void)player;
    ESP_LOGW(TAG, "FreeType is disabled; Chinese song names will show as boxes");
#endif
}

esp_err_t factory_music_player_init(factory_music_player_t *player,
                                     lv_disp_t *disp,
                                     lv_obj_t *factory_screen,
                                     esp_codec_dev_handle_t speaker,
                                     esp_codec_dev_handle_t mic)
{
    ESP_RETURN_ON_FALSE(player, ESP_ERR_INVALID_ARG, TAG, "null player");
    ESP_RETURN_ON_FALSE(speaker, ESP_ERR_INVALID_ARG, TAG, "null speaker handle");
    memset(player, 0, sizeof(*player));

    player->disp = disp;
    player->factory_screen = factory_screen;
    player->speaker = speaker;
    player->mic = mic;
    player->volume = 55;
    player->current_index = 0;
    player->sample_rate = MUSIC_SAMPLE_RATE;
    player->played_bytes = 0;
    player->state = MUSIC_PLAYER_STATE_IDLE;

    /* Load CJK font (from SD card) for Chinese song names. SD card is already
     * mounted by the caller (on_music_player_button). */
    music_load_cn_font(player);

    player->lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(player->lock, ESP_ERR_NO_MEM, TAG, "mutex alloc failed");

    /* Allocate task stack from PSRAM to avoid exhausting internal DRAM */
    player->task_stack = (StackType_t *)heap_caps_malloc(
        MUSIC_TASK_STACK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!player->task_stack) {
        ESP_LOGE(TAG, "Failed to allocate %d bytes task stack from PSRAM", MUSIC_TASK_STACK_BYTES);
        vSemaphoreDelete(player->lock);
        player->lock = NULL;
        return ESP_ERR_NO_MEM;
    }

    size_t free_heap = esp_get_free_heap_size();
    size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "Free heap: internal=%d, psram=%d, total=%d",
             free_internal, free_psram, free_heap);
    ESP_LOGI(TAG, "Creating music_player task on core %d with %d bytes stack in PSRAM",
             MUSIC_TASK_CORE, MUSIC_TASK_STACK_BYTES);

    player->task = xTaskCreateStaticPinnedToCore(
        music_player_task,
        "music_player",
        MUSIC_TASK_STACK_WORDS,
        player,
        MUSIC_TASK_PRIORITY,
        player->task_stack,
        &player->task_buffer,
        MUSIC_TASK_CORE);

    if (!player->task) {
        ESP_LOGE(TAG, "xTaskCreateStaticPinnedToCore failed: free_internal=%d, free_psram=%d",
                 free_internal, free_psram);
        free(player->task_stack);
        player->task_stack = NULL;
        vSemaphoreDelete(player->lock);
        player->lock = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Music player initialized");
    return ESP_OK;
}

esp_err_t factory_music_player_play(factory_music_player_t *player, int index)
{
    ESP_RETURN_ON_FALSE(player, ESP_ERR_INVALID_ARG, TAG, "null player");
    if (index < 0 || index >= player->file_count) {
        ESP_LOGE(TAG, "Invalid index: %d (count=%d)", index, player->file_count);
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(player->lock, portMAX_DELAY);
    player->stop_requested = true;
    /* Wait a tick for task to notice */
    xSemaphoreGive(player->lock);
    vTaskDelay(pdMS_TO_TICKS(50));

    xSemaphoreTake(player->lock, portMAX_DELAY);
    player->current_index = index;
    player->stop_requested = false;
    player->pause_requested = false;
    player->played_bytes = 0;
    player->state = MUSIC_PLAYER_STATE_PLAYING;
    xSemaphoreGive(player->lock);

    ESP_LOGI(TAG, "Playing index %d: %s", index, player->file_list[index].name);
    return ESP_OK;
}

void factory_music_player_toggle(factory_music_player_t *player)
{
    if (!player) return;

    xSemaphoreTake(player->lock, portMAX_DELAY);
    if (player->state == MUSIC_PLAYER_STATE_PLAYING) {
        player->pause_requested = true;
        player->state = MUSIC_PLAYER_STATE_PAUSED;
    } else if (player->state == MUSIC_PLAYER_STATE_PAUSED) {
        player->pause_requested = false;
        player->state = MUSIC_PLAYER_STATE_PLAYING;
    }
    xSemaphoreGive(player->lock);
}

esp_err_t factory_music_player_stop(factory_music_player_t *player)
{
    ESP_RETURN_ON_FALSE(player, ESP_ERR_INVALID_ARG, TAG, "null player");

    xSemaphoreTake(player->lock, portMAX_DELAY);
    player->stop_requested = true;
    player->pause_requested = false;
    player->state = MUSIC_PLAYER_STATE_IDLE;
    xSemaphoreGive(player->lock);

    return ESP_OK;
}

void factory_music_player_next(factory_music_player_t *player)
{
    if (!player || player->file_count == 0) return;
    int next = player->current_index + 1;
    if (next >= player->file_count) next = 0;
    factory_music_player_play(player, next);
}

void factory_music_player_prev(factory_music_player_t *player)
{
    if (!player || player->file_count == 0) return;
    int prev = player->current_index - 1;
    if (prev < 0) prev = player->file_count - 1;
    factory_music_player_play(player, prev);
}

void factory_music_player_set_volume(factory_music_player_t *player, int volume)
{
    if (!player) return;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    player->volume = volume;
    esp_codec_dev_set_out_vol(player->speaker, volume);
}

/* ---- LVGL Event Handlers ---- */

static void on_music_list_item_click(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    factory_music_player_t *player = (factory_music_player_t *)lv_event_get_user_data(e);
    int index = (int)(intptr_t)lv_obj_get_user_data(btn);
    factory_music_player_play(player, index);
}

static void on_music_play_click(lv_event_t *e)
{
    factory_music_player_t *player = (factory_music_player_t *)lv_event_get_user_data(e);
    if (player->state == MUSIC_PLAYER_STATE_IDLE || player->state == MUSIC_PLAYER_STATE_ERROR) {
        if (player->file_count > 0) {
            factory_music_player_play(player, player->current_index);
        }
    } else {
        factory_music_player_toggle(player);
    }
}

static void on_music_prev_click(lv_event_t *e)
{
    factory_music_player_t *player = (factory_music_player_t *)lv_event_get_user_data(e);
    factory_music_player_prev(player);
}

static void on_music_next_click(lv_event_t *e)
{
    factory_music_player_t *player = (factory_music_player_t *)lv_event_get_user_data(e);
    factory_music_player_next(player);
}

static void on_music_back_click(lv_event_t *e)
{
    factory_music_player_t *player = (factory_music_player_t *)lv_event_get_user_data(e);
    factory_music_player_stop(player);
    if (player->ui_timer) {
        lv_timer_del(player->ui_timer);
        player->ui_timer = NULL;
    }
    lv_disp_load_scr(player->factory_screen);
}

static void on_volume_slider_changed(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    factory_music_player_t *player = (factory_music_player_t *)lv_event_get_user_data(e);
    int vol = (int)lv_slider_get_value(slider);
    factory_music_player_set_volume(player, vol);
}

/* ---- UI Creation ---- */

/* Periodic UI refresh while the music player screen is active */
static void music_ui_timer_cb(lv_timer_t *timer)
{
    factory_music_player_update_ui((factory_music_player_t *)lv_timer_get_user_data(timer));
}

void factory_music_player_show(factory_music_player_t *player)
{
    if (!player) return;

    /* Use the loaded CJK font for song names when available, else the Latin one */
    const lv_font_t *name_font = player->cn_font ? player->cn_font : &lv_font_montserrat_14;
    const lv_font_t *title_font = player->cn_font ? player->cn_font : &lv_font_montserrat_18;

    lv_obj_t *scr = lv_obj_create(NULL);
    player->screen = scr;
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, COLOR_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    /* ---- Header ---- */
    lv_obj_t *header = lv_obj_create(scr);
    lv_obj_set_size(header, 800, 60);
    lv_obj_set_pos(header, 0, 0);
    lv_obj_set_style_radius(header, 0, 0);
    lv_obj_set_style_bg_color(header, COLOR_PANEL, 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_pad_all(header, 0, 0);

    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text(title, "Music Player");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, COLOR_TEXT, 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 20, 0);

    /* Back button */
    player->back_btn = lv_btn_create(header);
    lv_obj_set_size(player->back_btn, 80, 36);
    lv_obj_align(player->back_btn, LV_ALIGN_RIGHT_MID, -16, 0);
    lv_obj_set_style_radius(player->back_btn, 18, 0);
    lv_obj_set_style_bg_color(player->back_btn, COLOR_STOP, 0);
    lv_obj_set_style_bg_opa(player->back_btn, LV_OPA_90, 0);
    lv_obj_set_style_border_width(player->back_btn, 0, 0);
    lv_obj_set_style_pad_all(player->back_btn, 0, 0);
    lv_obj_add_event_cb(player->back_btn, on_music_back_click, LV_EVENT_CLICKED, player);
    lv_obj_t *back_label = lv_label_create(player->back_btn);
    lv_label_set_text(back_label, LV_SYMBOL_LEFT " Back");
    lv_obj_set_style_text_color(back_label, COLOR_TEXT, 0);
    lv_obj_center(back_label);

    /* ---- Song List ---- */
    lv_obj_t *list_area = lv_obj_create(scr);
    lv_obj_set_size(list_area, 780, 280);
    lv_obj_set_pos(list_area, 10, 70);
    lv_obj_set_style_radius(list_area, 16, 0);
    lv_obj_set_style_bg_color(list_area, COLOR_PANEL, 0);
    lv_obj_set_style_bg_opa(list_area, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list_area, 1, 0);
    lv_obj_set_style_border_color(list_area, COLOR_ACCENT, 0);
    lv_obj_set_style_pad_all(list_area, 4, 0);
    lv_obj_set_scroll_snap_x(list_area, LV_SCROLL_SNAP_NONE);
    lv_obj_set_scroll_snap_y(list_area, LV_SCROLL_SNAP_NONE);

    /* Create list container for scrollable song buttons */
    player->list_cont = lv_obj_create(list_area);
    lv_obj_remove_style_all(player->list_cont);
    lv_obj_set_size(player->list_cont, 760, LV_PCT(100));
    lv_obj_set_pos(player->list_cont, 0, 0);
    lv_obj_set_flex_flow(player->list_cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(player->list_cont, 4, 0);
    lv_obj_set_style_pad_row(player->list_cont, 4, 0);

    /* Populate song list */
    for (int i = 0; i < player->file_count; i++) {
        lv_obj_t *row = lv_obj_create(player->list_cont);
        lv_obj_set_size(row, LV_PCT(100), 44);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_bg_color(row, COLOR_SURFACE, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 8, 0);
        lv_obj_set_style_pad_left(row, 12, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        /* Store index as user data */
        lv_obj_set_user_data(row, (void *)(intptr_t)i);
        lv_obj_add_event_cb(row, on_music_list_item_click, LV_EVENT_CLICKED, player);

        /* Index number */
        lv_obj_t *idx_label = lv_label_create(row);
        char idx[8];
        snprintf(idx, sizeof(idx), "%02d", i + 1);
        lv_label_set_text(idx_label, idx);
        lv_obj_set_style_text_font(idx_label, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(idx_label, COLOR_ACCENT, 0);
        lv_obj_align(idx_label, LV_ALIGN_LEFT_MID, 0, 0);

        /* Song name */
        lv_obj_t *name_label = lv_label_create(row);
        lv_label_set_text(name_label, player->file_list[i].name);
        lv_obj_set_style_text_font(name_label, name_font, 0);
        lv_obj_set_style_text_color(name_label, COLOR_TEXT, 0);
        lv_obj_align(name_label, LV_ALIGN_LEFT_MID, 36, 0);

        /* File size (KB/MB) */
        lv_obj_t *size_label = lv_label_create(row);
        char sz[24];
        size_t bytes = player->file_list[i].size;
        if (bytes > 1024 * 1024) {
            snprintf(sz, sizeof(sz), "%.1f MB", bytes / (1024.0f * 1024.0f));
        } else if (bytes > 1024) {
            snprintf(sz, sizeof(sz), "%.0f KB", bytes / 1024.0f);
        } else {
            snprintf(sz, sizeof(sz), "%zu B", bytes);
        }
        lv_label_set_text(size_label, sz);
        lv_obj_set_style_text_font(size_label, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(size_label, COLOR_MUTED, 0);
        lv_obj_align(size_label, LV_ALIGN_RIGHT_MID, -8, 0);
    }

    /* ---- Playback Controls ---- */
    lv_obj_t *ctrl_area = lv_obj_create(scr);
    lv_obj_set_size(ctrl_area, 780, 100);
    lv_obj_set_pos(ctrl_area, 10, 360);
    lv_obj_set_style_radius(ctrl_area, 16, 0);
    lv_obj_set_style_bg_color(ctrl_area, COLOR_PANEL, 0);
    lv_obj_set_style_bg_opa(ctrl_area, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ctrl_area, 1, 0);
    lv_obj_set_style_border_color(ctrl_area, COLOR_SURFACE, 0);
    lv_obj_set_style_pad_all(ctrl_area, 0, 0);
    lv_obj_clear_flag(ctrl_area, LV_OBJ_FLAG_SCROLLABLE);

    /* Current song label */
    player->song_label = lv_label_create(ctrl_area);
    lv_obj_set_size(player->song_label, 600, 22);
    lv_obj_set_pos(player->song_label, 20, 8);
    lv_obj_set_style_text_font(player->song_label, title_font, 0);
    lv_obj_set_style_text_color(player->song_label, COLOR_TEXT, 0);
    if (player->file_count > 0 && player->current_index < player->file_count) {
        lv_label_set_text(player->song_label, player->file_list[player->current_index].name);
    } else {
        lv_label_set_text(player->song_label, "No songs loaded");
    }

    /* Progress bar */
    player->progress_bar = lv_bar_create(ctrl_area);
    lv_obj_set_size(player->progress_bar, 740, 8);
    lv_obj_set_pos(player->progress_bar, 20, 34);
    lv_bar_set_range(player->progress_bar, 0, 100);
    lv_bar_set_value(player->progress_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(player->progress_bar, COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(player->progress_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(player->progress_bar, COLOR_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_radius(player->progress_bar, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(player->progress_bar, 4, LV_PART_INDICATOR);

    /* Control buttons row */
    lv_obj_t *btn_row = lv_obj_create(ctrl_area);
    lv_obj_remove_style_all(btn_row);
    lv_obj_set_size(btn_row, 400, 48);
    lv_obj_align(btn_row, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_flex_flow(btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* Prev button */
    player->btn_prev = lv_btn_create(btn_row);
    lv_obj_set_size(player->btn_prev, 64, 42);
    lv_obj_set_style_radius(player->btn_prev, 21, 0);
    lv_obj_set_style_bg_color(player->btn_prev, COLOR_SURFACE, 0);
    lv_obj_set_style_border_width(player->btn_prev, 0, 0);
    lv_obj_add_event_cb(player->btn_prev, on_music_prev_click, LV_EVENT_CLICKED, player);
    lv_obj_t *prev_lbl = lv_label_create(player->btn_prev);
    lv_label_set_text(prev_lbl, LV_SYMBOL_PREV);
    lv_obj_set_style_text_color(prev_lbl, COLOR_TEXT, 0);
    lv_obj_center(prev_lbl);

    /* Play/Pause button */
    player->btn_play = lv_btn_create(btn_row);
    lv_obj_set_size(player->btn_play, 80, 42);
    lv_obj_set_style_radius(player->btn_play, 21, 0);
    lv_obj_set_style_bg_color(player->btn_play, COLOR_PLAY, 0);
    lv_obj_set_style_border_width(player->btn_play, 0, 0);
    lv_obj_add_event_cb(player->btn_play, on_music_play_click, LV_EVENT_CLICKED, player);
    lv_obj_t *play_lbl = lv_label_create(player->btn_play);
    lv_label_set_text(play_lbl, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(play_lbl, COLOR_TEXT, 0);
    lv_obj_center(play_lbl);

    /* Next button */
    player->btn_next = lv_btn_create(btn_row);
    lv_obj_set_size(player->btn_next, 64, 42);
    lv_obj_set_style_radius(player->btn_next, 21, 0);
    lv_obj_set_style_bg_color(player->btn_next, COLOR_SURFACE, 0);
    lv_obj_set_style_border_width(player->btn_next, 0, 0);
    lv_obj_add_event_cb(player->btn_next, on_music_next_click, LV_EVENT_CLICKED, player);
    lv_obj_t *next_lbl = lv_label_create(player->btn_next);
    lv_label_set_text(next_lbl, LV_SYMBOL_NEXT);
    lv_obj_set_style_text_color(next_lbl, COLOR_TEXT, 0);
    lv_obj_center(next_lbl);

    /* ---- Volume Slider ---- */
    lv_obj_t *vol_area = lv_obj_create(scr);
    lv_obj_set_size(vol_area, 780, 50);
    lv_obj_set_pos(vol_area, 10, 470);
    lv_obj_set_style_radius(vol_area, 12, 0);
    lv_obj_set_style_bg_color(vol_area, COLOR_PANEL, 0);
    lv_obj_set_style_bg_opa(vol_area, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(vol_area, 1, 0);
    lv_obj_set_style_border_color(vol_area, COLOR_SURFACE, 0);
    lv_obj_set_style_pad_all(vol_area, 8, 0);
    lv_obj_clear_flag(vol_area, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *vol_label = lv_label_create(vol_area);
    lv_label_set_text(vol_label, LV_SYMBOL_VOLUME_MAX " Volume");
    lv_obj_set_style_text_font(vol_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(vol_label, COLOR_MUTED, 0);
    lv_obj_align(vol_label, LV_ALIGN_LEFT_MID, 16, 0);

    player->vol_slider = lv_slider_create(vol_area);
    lv_obj_set_size(player->vol_slider, 500, 8);
    lv_obj_align(player->vol_slider, LV_ALIGN_RIGHT_MID, -16, 0);
    lv_slider_set_range(player->vol_slider, 0, 100);
    lv_slider_set_value(player->vol_slider, player->volume, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(player->vol_slider, COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(player->vol_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(player->vol_slider, COLOR_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(player->vol_slider, COLOR_ACCENT, LV_PART_KNOB);
    lv_obj_add_event_cb(player->vol_slider, on_volume_slider_changed, LV_EVENT_VALUE_CHANGED, player);

    /* ---- Status label ---- */
    player->status_label = lv_label_create(scr);
    lv_obj_set_pos(player->status_label, 10, 530);
    lv_obj_set_style_text_font(player->status_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(player->status_label, COLOR_MUTED, 0);
    lv_label_set_text(player->status_label, "Ready - Select a song to play");

    /* Show screen */
    lv_scr_load(scr);

    /* Start periodic UI refresh */
    if (!player->ui_timer) {
        player->ui_timer = lv_timer_create(music_ui_timer_cb, 100, player);
    }
}

void factory_music_player_update_ui(factory_music_player_t *player)
{
    if (!player || !player->screen || !lv_obj_is_valid(player->screen)) return;

    /* Update song label */
    if (player->file_count > 0 && player->current_index >= 0 &&
        player->current_index < player->file_count) {
        lv_label_set_text(player->song_label, player->file_list[player->current_index].name);
    }

    /* Update progress bar from compressed bytes consumed vs file size */
    if (player->progress_bar) {
        size_t total = 0;
        if (player->file_count > 0 && player->current_index >= 0 &&
            player->current_index < player->file_count) {
            total = player->file_list[player->current_index].size;
        }
        int pct = 0;
        if (total > 0) {
            pct = (int)((player->played_bytes * 100) / total);
            if (pct > 100) pct = 100;
        }
        lv_bar_set_value(player->progress_bar, pct, LV_ANIM_OFF);
    }

    /* Update play/pause button */
    if (player->state == MUSIC_PLAYER_STATE_PLAYING) {
        lv_obj_t *lbl = lv_obj_get_child(player->btn_play, 0);
        lv_label_set_text(lbl, LV_SYMBOL_PAUSE);
        lv_obj_set_style_bg_color(player->btn_play, COLOR_STOP, 0);
    } else if (player->state == MUSIC_PLAYER_STATE_PAUSED) {
        lv_obj_t *lbl = lv_obj_get_child(player->btn_play, 0);
        lv_label_set_text(lbl, LV_SYMBOL_PLAY);
        lv_obj_set_style_bg_color(player->btn_play, COLOR_ACCENT, 0);
    } else {
        lv_obj_t *lbl = lv_obj_get_child(player->btn_play, 0);
        lv_label_set_text(lbl, LV_SYMBOL_PLAY);
        lv_obj_set_style_bg_color(player->btn_play, COLOR_PLAY, 0);
    }

    /* Update status label */
    if (player->state == MUSIC_PLAYER_STATE_PLAYING) {
        char status[64];
        snprintf(status, sizeof(status), "Now Playing: %s  |  %d/%d",
                 player->file_list[player->current_index].name,
                 player->current_index + 1, player->file_count);
        lv_label_set_text(player->status_label, status);
    } else if (player->state == MUSIC_PLAYER_STATE_PAUSED) {
        lv_label_set_text(player->status_label, "Paused");
    } else if (player->state == MUSIC_PLAYER_STATE_ERROR) {
        lv_label_set_text(player->status_label, "Error: playback failed");
    } else {
        if (player->file_count > 0) {
            lv_label_set_text(player->status_label, "Ready - Select a song to play");
        } else {
            lv_label_set_text(player->status_label, "No MP3 files found on SD card");
        }
    }
}