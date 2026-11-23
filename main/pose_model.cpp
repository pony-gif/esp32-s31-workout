/*
 * pose_model.cpp —— ESP-DL 推理桥接（C++ 实现，对外提供 extern "C" 接口）
 *
 * 所有 API 均来自本工程 managed_components/espressif__esp-dl 3.3.15 源码：
 *   dl/model/include/dl_model_base.hpp        Model 构造 / run / get_output / profile
 *   vision/image/dl_image_preprocessor.hpp   ImagePreprocessor（RGB565 解码+缩放+归一化+量化）
 *   vision/detect/dl_pose_yolo11_postprocessor.hpp  yolo11posePostProcessor（17 关键点解码+NMS）
 *   vision/detect/dl_detect_define.hpp       result_t / anchor_point_stage_t
 *   fbs_loader/include/fbs_model.hpp         model_location_type_t
 *
 * 三个 stage 的 stride 由模型输出的 score{0,1,2} 张量 shape 自动推断，不硬编码。
 */
#include "pose_model.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <list>
#include <vector>

#include "app_config.h"
#include "dl_detect_define.hpp"
#include "dl_detect_postprocessor.hpp"
#include "dl_image_define.hpp"
#include "dl_image_preprocessor.hpp"
#include "dl_model_base.hpp"
#include "dl_pose_yolo11_postprocessor.hpp"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "pose_model";

static dl::Model                           *s_model = nullptr;
static dl::image::ImagePreprocessor        *s_pre   = nullptr;
static dl::detect::yolo11posePostProcessor *s_post  = nullptr;
static char  s_last_error[128] = {0};
static float s_mean[3] = { APP_CFG_MODEL_MEAN_R, APP_CFG_MODEL_MEAN_G, APP_CFG_MODEL_MEAN_B };
static float s_std[3]  = { APP_CFG_MODEL_STD_R,  APP_CFG_MODEL_STD_G,  APP_CFG_MODEL_STD_B };
static uint32_t s_frame_count = 0u;
static uint32_t s_total_sum_us = 0u;

extern "C" const char *pose_model_location(void)
{
#if POSE_MODEL_USE_FLASH_PARTITION
    return "flash partition 'model'";
#else
    return POSE_MODEL_SDCARD_PATH;
#endif
}

extern "C" const char *pose_model_last_error(void)
{
    return s_last_error;
}

extern "C" void pose_model_set_norm(const float mean[3], const float std[3])
{
    if (mean == nullptr || std == nullptr) {
        return;
    }
    for (int i = 0; i < 3; ++i) {
        s_mean[i] = mean[i];
        s_std[i] = std[i];
    }
    ESP_LOGI(TAG, "norm updated: mean=[%.2f,%.2f,%.2f] std=[%.2f,%.2f,%.2f]",
             s_mean[0], s_mean[1], s_mean[2], s_std[0], s_std[1], s_std[2]);
}

/* 从 score 张量的 H 自动推断 stride：stride = 模型输入边长 / H，offset = stride/2。 */
static bool build_stages(std::vector<dl::detect::anchor_point_stage_t> &stages)
{
    static const char *kScoreNames[3] = {"score0", "score1", "score2"};
    stages.clear();
    for (int i = 0; i < 3; ++i) {
        dl::TensorBase *t = s_model->get_output(kScoreNames[i]);
        if (t == nullptr || t->shape.size() < 3 || t->shape[1] <= 0) {
            std::snprintf(s_last_error, sizeof(s_last_error),
                          "missing or invalid output tensor %s", kScoreNames[i]);
            return false;
        }
        const int h = t->shape[1];
        const int stride = (int)APP_CFG_MODEL_INPUT_PX / h;
        if (stride <= 0) {
            std::snprintf(s_last_error, sizeof(s_last_error),
                          "cannot infer stride from %s shape H=%d", kScoreNames[i], h);
            return false;
        }
        stages.push_back({stride, stride, stride / 2, stride / 2});
        ESP_LOGI(TAG, "stage %d: tensor=%s H=%d stride=%d offset=%d",
                 i, kScoreNames[i], h, stride, stride / 2);
    }
    return true;
}

static int32_t check_sdcard_file(void)
{
#if POSE_MODEL_USE_FLASH_PARTITION
    return POSE_MODEL_OK;   /* Flash 分区由分区表保证，esptool 烧录时校验 */
#else
    FILE *f = std::fopen(POSE_MODEL_SDCARD_PATH, "rb");
    if (f == nullptr) {
        /* 无法区分「SD 未挂载」与「文件缺失」，用挂载点是否存在判断。 */
        FILE *root = std::fopen("/sdcard/", "r");
        const int32_t rc = (root == nullptr) ? POSE_MODEL_ERR_NO_SD : POSE_MODEL_ERR_NO_FILE;
        if (root != nullptr) {
            std::fclose(root);
        }
        std::snprintf(s_last_error, sizeof(s_last_error),
                      (rc == POSE_MODEL_ERR_NO_SD) ? "SD card not mounted at /sdcard"
                                                  : "model file missing on SD card");
        return rc;
    }
    std::fclose(f);
    return POSE_MODEL_OK;
#endif
}

extern "C" int32_t pose_model_init(void)
{
    if (s_model != nullptr) {
        return POSE_MODEL_OK;
    }
    s_last_error[0] = '\0';

    const int32_t file_ret = check_sdcard_file();
    if (file_ret != POSE_MODEL_OK) {
        ESP_LOGE(TAG, "model source check failed: %s", s_last_error);
        return file_ret;
    }

    const char *loc =
#if POSE_MODEL_USE_FLASH_PARTITION
        POSE_MODEL_PARTITION_LABEL;
    const fbs::model_location_type_t location = fbs::MODEL_LOCATION_IN_FLASH_PARTITION;
#else
        POSE_MODEL_SDCARD_PATH;
    const fbs::model_location_type_t location = fbs::MODEL_LOCATION_IN_SDCARD;
#endif

    ESP_LOGI(TAG, "loading model from %s ...", pose_model_location());
    /* 工程未启用 CONFIG_COMPILER_CXX_EXCEPTIONS，不能用 try/catch；
     * ESP-IDF 的 new 失败会直接 abort，因此只做 nullptr 检查。 */
    /* max_internal_size=256KB：让 greedy 内存管理器把执行序靠前的热张量（大特征图）
     * 放进内部 SRAM。profile 热点为 model.0/model.2 等早期卷积（8.1/7.6ms），
     * 它们的特征图最值钱。内部 RAM 余量实测 186KB/最大块 136KB（draw buffer 已移
     * PSRAM），256KB 预算后运行期余量约 90KB，仍够小件 DMA 分配。 */
    s_model = new dl::Model(loc, location, 256 * 1024, dl::MEMORY_MANAGER_GREEDY, nullptr, true);
    if (s_model == nullptr) {
        std::snprintf(s_last_error, sizeof(s_last_error), "dl::Model returned null");
        return POSE_MODEL_ERR_LOAD;
    }

    std::vector<dl::detect::anchor_point_stage_t> stages;
    if (!build_stages(stages)) {
        ESP_LOGE(TAG, "stage inference failed: %s", s_last_error);
        pose_model_deinit();
        return POSE_MODEL_ERR_LOAD;
    }

    const std::array<float, 3> mean = {s_mean[0], s_mean[1], s_mean[2]};
    const std::array<float, 3> stdv = {s_std[0], s_std[1], s_std[2]};
    /* factory_demo_camera 的 source_buf 已做 BE->native 字节交换，实际为 RGB565LE。 */
    s_pre = new dl::image::ImagePreprocessor(s_model, mean, stdv, false, "images");
    s_post = new dl::detect::yolo11posePostProcessor(
        s_model, s_pre, APP_CFG_BOX_SCORE_MIN, APP_CFG_NMS_THRESH,
        (int)APP_CFG_TOPK, stages);

    ESP_LOGI(TAG, "model ready: input=%ux%u int8, score_thr=%.2f nms=%.2f topk=%u, norm mean=[%.1f] std=[%.1f]",
             (unsigned)APP_CFG_MODEL_INPUT_PX, (unsigned)APP_CFG_MODEL_INPUT_PX,
             (double)APP_CFG_BOX_SCORE_MIN, (double)APP_CFG_NMS_THRESH,
             (unsigned)APP_CFG_TOPK, (double)s_mean[0], (double)s_std[0]);
    ESP_LOGW(TAG, "normalization comes from app_config.h defaults; verify against model metadata before production");
    /* 启动时按耗时降序打印每层 latency + 内存摘要，定位热点换算子。
     * 默认关闭（APP_CFG_MODEL_PROFILE_AUTO=0）：逐行打印会占满一个核约 5 秒，
     * 触发 task_wdt（IDLE 饿死）并让开机画面闪一下。 */
#if APP_CFG_MODEL_PROFILE_AUTO
    s_model->profile(true);
#endif
    return POSE_MODEL_OK;
}

extern "C" void pose_model_deinit(void)
{
    delete s_post;  s_post = nullptr;
    delete s_pre;   s_pre = nullptr;
    delete s_model; s_model = nullptr;
}

extern "C" uint8_t pose_model_is_ready(void)
{
    return (uint8_t)(s_model != nullptr && s_pre != nullptr && s_post != nullptr);
}

extern "C" void pose_model_print_profile(void)
{
    if (s_model != nullptr) {
        s_model->profile();
    } else {
        ESP_LOGW(TAG, "model not loaded, skip profile");
    }
}

/* ---- 单人目标跟踪 ----------------------------------------------------
 * 之前每帧都重新选「得分最高的人」：画面里出现第二个人、或同一人的框分数抖动，
 * 就会在两帧之间**换人** —— 骨架直接整体瞬移，看起来就是"关键点乱飘"。
 * 现在优先选「与上一帧同一人」（关键点重心最近）的候选；只有重心位移超过
 * 画面尺寸 1/4 才认为原目标已离开，退回按分数选。 */
static float s_track_cx;
static float s_track_cy;
static bool  s_track_valid = false;

/* 用有效关键点的重心代表"这个人在哪"，不依赖检测框字段（不同后处理版本字段名不同）。 */
static void model_kp_centroid(const dl::detect::result_t &r, float *cx, float *cy)
{
    float sx = 0.0f;
    float sy = 0.0f;
    int n = 0;
    for (size_t i = 0u; i + 1u < r.keypoint.size(); i += 2u) {
        const int x = r.keypoint[i];
        const int y = r.keypoint[i + 1u];
        if (x > 0 && y > 0) {
            sx += (float)x;
            sy += (float)y;
            n++;
        }
    }
    *cx = (n > 0) ? (sx / (float)n) : 0.0f;
    *cy = (n > 0) ? (sy / (float)n) : 0.0f;
}

extern "C" uint8_t pose_model_run(const uint8_t *rgb565, uint16_t width, uint16_t height,
                                  pose_frame_t *out, pose_model_stats_t *stats)
{
    if (rgb565 == nullptr || out == nullptr || width == 0u || height == 0u) {
        return 0u;
    }
    if (!pose_model_is_ready()) {
        return 0u;
    }

    dl::image::img_t img;
    img.data = const_cast<uint8_t *>(rgb565);
    img.width = width;
    img.height = height;
    img.pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565LE;

    const int64_t t0 = esp_timer_get_time();
    s_pre->preprocess(img);
    const int64_t t1 = esp_timer_get_time();
    s_model->run();
    const int64_t t2 = esp_timer_get_time();
    s_post->clear_result();
    s_post->postprocess();
    std::list<dl::detect::result_t> &results = s_post->get_result(width, height);
    const int64_t t3 = esp_timer_get_time();

    if (stats != nullptr) {
        stats->preprocess_us = (uint32_t)(t1 - t0);
        stats->infer_us = (uint32_t)(t2 - t1);
        stats->postprocess_us = (uint32_t)(t3 - t2);
        stats->total_us = (uint32_t)(t3 - t0);
        s_frame_count++;
        s_total_sum_us += stats->total_us;
        stats->frame_count = s_frame_count;
        stats->avg_total_us = s_total_sum_us / s_frame_count;
    }

    /* 单人边界：优先沿用上一帧的目标，避免多人场景下换人。
     * （跟踪状态 s_track_* 与 model_kp_centroid() 定义在文件级，见本函数上方。） */
    const dl::detect::result_t *best = nullptr;
    float best_cx = 0.0f;
    float best_cy = 0.0f;
    if (s_track_valid) {
        float best_d2 = 1e18f;
        for (const auto &r : results) {
            float cx = 0.0f;
            float cy = 0.0f;
            model_kp_centroid(r, &cx, &cy);
            const float dx = cx - s_track_cx;
            const float dy = cy - s_track_cy;
            const float d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best = &r;
                best_cx = cx;
                best_cy = cy;
            }
        }
        const float limit = 0.25f * (float)width;   /* 位移超过画面 1/4 视为换人 */
        if (best != nullptr && best_d2 > limit * limit) {
            best = nullptr;
        }
    }
    if (best == nullptr) {
        for (const auto &r : results) {
            if (best == nullptr || r.score > best->score) {
                best = &r;
            }
        }
        if (best != nullptr) {
            model_kp_centroid(*best, &best_cx, &best_cy);
        }
    }
    if (best == nullptr) {
        s_track_valid = false;
        std::snprintf(s_last_error, sizeof(s_last_error), "no person detected (score_thr=%.2f)",
                      (double)APP_CFG_BOX_SCORE_MIN);
        return 0u;
    }
    s_track_cx = best_cx;
    s_track_cy = best_cy;
    s_track_valid = true;

    std::memset(out, 0, sizeof(*out));
    out->box_score = best->score;
    out->timestamp_ms = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t valid = 0u;
    for (uint32_t k = 0u; k < APP_KP_COUNT; ++k) {
        const uint32_t ix = k * 2u;
        if (ix + 1u >= best->keypoint.size()) {
            break;
        }
        const int x = best->keypoint[ix];
        const int y = best->keypoint[ix + 1u];
        /* 越界点必须丢弃：官方后处理只保证"点在框内且 kpt conf>=0.5"，
         * 但框本身可能超出图像（人在画面边缘），此时 x/y 会是负数或 >= 尺寸。
         * 早期只判 x>0 && y>0，越界点照样被当成有效点画到角落 —— 这也是
         * "关键点乱飘"的一个来源。 */
        if (x > 0 && y > 0 && x < width && y < height) {
            out->kp[k].x = (float)x;
            out->kp[k].y = (float)y;
            /* 官方 postprocessor 内部按 kpt conf>=0.5 过滤，只输出 (x,y)。
             * 有效点统一带检测框分数，无效点保持 (0,0) 且 score=0。 */
            out->kp[k].score = best->score;
            valid++;
        }
    }
    out->valid_kp_count = (uint8_t)valid;
    out->frame_id = s_frame_count;
    if (stats != nullptr) {
        out->preprocess_us = stats->preprocess_us;
        out->infer_us = stats->infer_us;
        out->postprocess_us = stats->postprocess_us;
    }
    return 1u;
}
