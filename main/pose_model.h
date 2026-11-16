/*
 * pose_model.h —— ESP-DL YOLO11n-Pose 模型接入（C 接口，实现为 C++）
 *
 * 模型：espdet_yolo11n_pose_160_160_coco.espdl（EDL2 / INT8 / 160x160 / COCO 17 点）
 * 输出张量 box{0,1,2} / score{0,1,2} / kpt{0,1,2} 与 esp-dl 官方
 * dl::detect::yolo11posePostProcessor 完全对应，因此直接复用官方解码器。
 *
 * 放置方案由 POSE_MODEL_USE_FLASH_PARTITION 编译期切换（论文对照实验）：
 *   1 = Flash 独立分区 "model"（默认，随 idf.py flash 烧录）
 *   0 = MicroSD 卡 /sdcard/espdet_yolo11n_pose_160_160_coco.espdl
 *
 * 错误路径：SD 未挂载 / 模型文件缺失 / 加载失败，均返回明确错误码并打日志。
 */
#ifndef POSE_MODEL_H
#define POSE_MODEL_H

#include <stdint.h>
#include "app_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef POSE_MODEL_USE_FLASH_PARTITION
#define POSE_MODEL_USE_FLASH_PARTITION 1
#endif

#define POSE_MODEL_PARTITION_LABEL "model"
#define POSE_MODEL_SDCARD_PATH     "/sdcard/espdet_yolo11n_pose_160_160_coco.espdl"

#define POSE_MODEL_OK              (0)
#define POSE_MODEL_ERR_ARG        (-1)
#define POSE_MODEL_ERR_NO_SD      (-2)
#define POSE_MODEL_ERR_NO_FILE    (-3)
#define POSE_MODEL_ERR_LOAD       (-4)
#define POSE_MODEL_ERR_NOT_READY  (-5)
#define POSE_MODEL_ERR_NO_PERSON  (-6)

typedef struct {
    uint32_t preprocess_us;
    uint32_t infer_us;
    uint32_t postprocess_us;
    uint32_t total_us;
    uint32_t frame_count;
    uint32_t avg_total_us;      /* 滑动平均，用于降级判定 */
} pose_model_stats_t;

/* 加载模型；失败时保持未就绪，调用方可回退到 mock 数据源。 */
int32_t pose_model_init(void);
void    pose_model_deinit(void);
uint8_t pose_model_is_ready(void);
const char *pose_model_location(void);

/*
 * 对一帧 RGB565_BE 图像做预处理 -> 推理 -> 官方后处理，输出 pose_frame_t。
 * 只取检测分数最高的一人（单人边界）；(0,0) 关键点按官方约定写成无效。
 * 返回 1 表示 out 已填充；0 表示未检出人 / 模型未就绪。
 */
uint8_t pose_model_run(const uint8_t *rgb565, uint16_t width, uint16_t height,
                       pose_frame_t *out, pose_model_stats_t *stats);

/* 打印模型内存与逐层耗时剖析（官方 dl::Model::profile()）。 */
void pose_model_print_profile(void);

/* 归一化参数运行时覆盖（默认见 app_config.h，实机标定后可调）。 */
void pose_model_set_norm(const float mean[3], const float std[3]);

/* 最近一次初始化错误信息 */
const char *pose_model_last_error(void);

#ifdef __cplusplus
}
#endif

#endif /* POSE_MODEL_H */
