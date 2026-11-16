set(WORKOUT_UI_DIR "${CMAKE_CURRENT_LIST_DIR}/../ui")

# 仅纳入健身 UI：咖啡机页面/组件/图片/字库目录已整体删除
file(GLOB WORKOUT_UI_SRCS
    "${WORKOUT_UI_DIR}/ui.c"
    "${WORKOUT_UI_DIR}/ui_workout.c"
    "${WORKOUT_UI_DIR}/screens/ui_Screen_Workout_*.c"
)

idf_component_register(
    SRCS
        "main.c"
        "factory_demo_audio.c"
        "factory_demo_camera.c"
        "factory_demo_isp_dump.c"
        "factory_demo_net.c"
        "factory_music_player.c"
        "factory_demo_usb_hid.c"
        "factory_demo_uvc.c"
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
        ${WORKOUT_UI_SRCS}
    INCLUDE_DIRS "."
        "${WORKOUT_UI_DIR}"
        "${WORKOUT_UI_DIR}/screens"
    REQUIRES esp32_s31_korvo esp_timer heap esp_driver_ppa esp_lvgl_adapter esp_lv_decoder esp_mmap_assets
             esp_wifi esp_netif esp_event nvs_flash bt ieee802154
             esp_video esp_cam_sensor spi_flash esp_app_format
             espressif__esp-dl
)

# ESP-DL 模型随固件烧录到独立 Flash 分区 "model"（见 partitions.csv）。
# 论文对照实验：把 pose_model.h 的 POSE_MODEL_USE_FLASH_PARTITION 改成 0
# 即切换为从 /sdcard/ 加载，此时不要烧录该分区也可以。
set(model_file "${CMAKE_CURRENT_LIST_DIR}/../espdet_yolo11n_pose_160_160_coco.espdl")
esptool_py_flash_to_partition(flash "model" "${model_file}")
