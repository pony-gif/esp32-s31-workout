set(WORKOUT_UI_DIR "${CMAKE_CURRENT_LIST_DIR}/../ui")

# 仅纳入健身 UI：咖啡机页面/组件/图片/字库目录已整体删除
file(GLOB WORKOUT_UI_SRCS
    "${WORKOUT_UI_DIR}/ui.c"
    "${WORKOUT_UI_DIR}/ui_workout.c"
    "${WORKOUT_UI_DIR}/ui_font_cjk20.c"
    "${WORKOUT_UI_DIR}/screens/ui_Screen_Workout_*.c"
)

# 工厂测试功能按 Kconfig 开关条件编译（见 Kconfig.projbuild）。
# 默认全关：健身产品形态下这些模块没有消费者，剔除以省 flash/静态 RAM。
# 恢复：menuconfig -> "Factory demo feature switches" 打开对应开关。
set(FACTORY_OPTIONAL_SRCS "")
if(CONFIG_APP_FACTORY_AUDIO_ENABLE)
    list(APPEND FACTORY_OPTIONAL_SRCS "factory_demo_audio.c")
endif()
if(CONFIG_APP_FACTORY_UVC_ENABLE)
    list(APPEND FACTORY_OPTIONAL_SRCS "factory_demo_uvc.c")
endif()
if(CONFIG_APP_FACTORY_USB_HID_ENABLE)
    list(APPEND FACTORY_OPTIONAL_SRCS "factory_demo_usb_hid.c")
endif()
if(CONFIG_APP_FACTORY_NET_ENABLE)
    list(APPEND FACTORY_OPTIONAL_SRCS "factory_demo_net.c")
endif()
if(CONFIG_APP_MUSIC_PLAYER_ENABLE)
    list(APPEND FACTORY_OPTIONAL_SRCS "factory_music_player.c")
endif()
if(CONFIG_APP_ISP_DUMP_ENABLE)
    list(APPEND FACTORY_OPTIONAL_SRCS "factory_demo_isp_dump.c")
endif()

idf_component_register(
    SRCS
        "main.c"
        "factory_demo_camera.c"
        "app_events.c"
        "mock_pose_source.c"
        "pose_features.c"
        "pose_filter.c"
        "pose_fsm_common.c"
        "pose_fsm_squat.c"
        "pose_fsm_pushup.c"
        "pose_fsm_plank.c"
        "pose_eval.c"
        "pose_model.cpp"
        "device_usage.c"
        "voice_prompt.c"
        ${FACTORY_OPTIONAL_SRCS}
        ${WORKOUT_UI_SRCS}
    INCLUDE_DIRS "."
        "${WORKOUT_UI_DIR}"
        "${WORKOUT_UI_DIR}/screens"
    REQUIRES esp32_s31_korvo esp_timer heap esp_driver_ppa esp_lvgl_adapter esp_lv_decoder esp_mmap_assets
             esp_wifi esp_netif esp_event nvs_flash bt ieee802154
             esp_video esp_cam_sensor spi_flash esp_app_format
             espressif__esp-dl
    # 语音提示素材：16 kHz / 16 bit / 单声道裸 PCM（已剥离 WAV 头），
    # 由 tools/gen_voice_prompts.ps1 用 Windows 中文 TTS 生成。
    # memory-mapped，运行时零解码、零 malloc；10 句合计约 228 KB。
    EMBED_FILES
        "voice_pcm/p00_start.pcm"
        "voice_pcm/p01_countdown.pcm"
        "voice_pcm/p02_good.pcm"
        "voice_pcm/p03_knee.pcm"
        "voice_pcm/p04_hip_sag.pcm"
        "voice_pcm/p05_hip_pike.pcm"
        "voice_pcm/p06_range.pcm"
        "voice_pcm/p07_trunk.pcm"
        "voice_pcm/p08_paused.pcm"
        "voice_pcm/p09_asymmetry.pcm"
)

# ESP-DL 模型随固件烧录到独立 Flash 分区 "model"（见 partitions.csv）。
# 论文对照实验：把 pose_model.h 的 POSE_MODEL_USE_FLASH_PARTITION 改成 0
# 即切换为从 /sdcard/ 加载，此时不要烧录该分区也可以。
set(model_file "${CMAKE_CURRENT_LIST_DIR}/../espdet_yolo11n_pose_160_160_coco.espdl")
esptool_py_flash_to_partition(flash "model" "${model_file}")
