/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * MP3 music player using minimp3 and esp_codec_dev
 */

#ifndef FACTORY_MUSIC_PLAYER_H
#define FACTORY_MUSIC_PLAYER_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_codec_dev.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum number of MP3 files to list */
#define MP3_MAX_FILES           64

/* Maximum length of a file name */
#define MP3_FILE_NAME_MAX       128

/* Path to scan for MP3 files (SD card root) */
#define MP3_SCAN_PATH           "/sdcard"

/* Playback sampling rate used by the rest of the system (BSP default) */
#define MUSIC_DEFAULT_SAMPLE_RATE   48000

/* ---- Player state ---- */
typedef enum {
    MUSIC_PLAYER_STATE_IDLE = 0,
    MUSIC_PLAYER_STATE_PLAYING,
    MUSIC_PLAYER_STATE_PAUSED,
    MUSIC_PLAYER_STATE_ERROR,
} factory_music_player_state_t;

/* ---- File entry ---- */
typedef struct {
    char name[MP3_FILE_NAME_MAX];
    size_t size;
} factory_music_file_t;

/* ---- Player context ---- */
typedef struct factory_music_player_t {
    /* Synchronisation */
    SemaphoreHandle_t lock;

    /* Decode / playback task */
    TaskHandle_t task;
    StackType_t *task_stack;
    StaticTask_t task_buffer;

    /* Audio */
    esp_codec_dev_handle_t speaker;
    esp_codec_dev_handle_t mic;

    /* Playback metrics (updated by the task, read by UI refresh) */
    int sample_rate;                /* sample rate the speaker is currently configured to */
    size_t played_bytes;            /* compressed bytes consumed for the current track */

    /* LVGL display */
    lv_disp_t *disp;
    lv_obj_t *factory_screen;      /* screen to return to when back is pressed */
    lv_obj_t *screen;              /* the music player screen */
    lv_timer_t *ui_timer;          /* periodic UI refresh timer */
    const lv_font_t *cn_font;      /* FreeType CJK font for song names (NULL if not loaded) */

    /* File list */
    factory_music_file_t file_list[MP3_MAX_FILES];
    int file_count;
    int current_index;
    int volume;                     /* 0-100 */

    /* State */
    factory_music_player_state_t state;
    bool stop_requested;
    bool pause_requested;

    /* UI elements (filled by factory_music_player_show) */
    lv_obj_t *list_cont;
    lv_obj_t *song_label;
    lv_obj_t *progress_bar;
    lv_obj_t *status_label;
    lv_obj_t *btn_play;
    lv_obj_t *btn_prev;
    lv_obj_t *btn_next;
    lv_obj_t *vol_slider;
    lv_obj_t *back_btn;
} factory_music_player_t;

/* ---- Public API ---- */

/**
 * @brief Initialise the music player subsystem.
 *        Must be called once before any other music_player function.
 *
 * @param player         Player context (caller-allocated).
 * @param disp           LVGL display handle.
 * @param factory_screen Screen to return to when "Back" is pressed.
 * @param speaker        Already-opened esp_codec_dev speaker handle.
 * @param mic            esp_codec_dev microphone handle (closed while music plays).
 * @return ESP_OK on success.
 */
esp_err_t factory_music_player_init(factory_music_player_t *player,
                                    lv_disp_t *disp,
                                    lv_obj_t *factory_screen,
                                    esp_codec_dev_handle_t speaker,
                                    esp_codec_dev_handle_t mic);

/**
 * @brief Scan the SD card for MP3 files and populate file_list.
 *        Call after mounting the SD card and before showing the UI.
 *
 * @param player  Player context.
 * @return ESP_OK on success.  player->file_count may be 0.
 */
esp_err_t factory_music_player_scan(factory_music_player_t *player);

/**
 * @brief Build and load the LVGL music player screen.
 *        Once this is called, the player screen becomes the active LVGL screen.
 *
 * @param player  Player context.
 */
void factory_music_player_show(factory_music_player_t *player);

/**
 * @brief Start (or restart) playback of the file at the given index.
 *
 * @param player  Player context.
 * @param index   Index into file_list.
 * @return ESP_OK on success.
 */
esp_err_t factory_music_player_play(factory_music_player_t *player, int index);

/**
 * @brief Toggle between play and pause.
 *
 * @param player  Player context.
 */
void factory_music_player_toggle(factory_music_player_t *player);

/**
 * @brief Stop playback (resets state to IDLE).
 *
 * @param player  Player context.
 * @return ESP_OK on success.
 */
esp_err_t factory_music_player_stop(factory_music_player_t *player);

/**
 * @brief Skip to the next track.
 *
 * @param player  Player context.
 */
void factory_music_player_next(factory_music_player_t *player);

/**
 * @brief Go back to the previous track.
 *
 * @param player  Player context.
 */
void factory_music_player_prev(factory_music_player_t *player);

/**
 * @brief Set playback volume (0-100).
 *
 * @param player  Player context.
 * @param volume  Volume level 0-100.
 */
void factory_music_player_set_volume(factory_music_player_t *player, int volume);

/**
 * @brief Update the LVGL UI elements to reflect current state.
 *        Call periodically from a timer or UI refresh loop.
 *
 * @param player  Player context.
 */
void factory_music_player_update_ui(factory_music_player_t *player);

#ifdef __cplusplus
}
#endif

#endif /* FACTORY_MUSIC_PLAYER_H */