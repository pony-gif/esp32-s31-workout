/*
 * mock_pose_source.h —— 确定性合成姿态数据源（契约层）
 *
 * 用途：
 *   1. UI 阶段无摄像头/无模型时驱动骨架刷新与页面联调；
 *   2. 评估阶段作为单元测试输入，验证 FSM 状态迁移与错误检出。
 *
 * 特性：
 *   - 纯 C 实现（仅标准 C + 本工程契约头），不依赖 ESP-IDF / LVGL / BSP，
 *     可在 PC 上直接编译运行；
 *   - 不使用随机数，全部由常量数组与固定公式生成，序列完全可复现；
 *   - 深蹲 / 俯卧撑 / 平板支撑各一段，段末自动回绕循环重放；
 *   - 每段至少包含一次完整状态迁移，并注入一次典型错误与一次关键点丢失。
 *
 * 注意：合成骨架的几何只用于驱动状态机与 UI，不代表真实人体姿态比例；
 * 真实姿态由 esp-dl 模型输出，见 app_contract.md 的模块边界。
 */
#ifndef MOCK_POSE_SOURCE_H
#define MOCK_POSE_SOURCE_H

#include <stdint.h>
#include "app_types.h"
#include "app_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int32_t  mode;          /* workout_mode_t，init 时固定 */
    uint32_t frame_index;   /* 当前段内帧索引，[0, total_frames) */
    uint32_t loop_index;    /* 已循环次数，用于 frame_id 单调递增 */
    uint32_t total_frames;  /* 当前模式一段的总帧数 */
} mock_pose_source_t;

/* 初始化为指定动作的一段序列，并复位到首帧。mode 非法时回退为 WORKOUT_SQUAT。 */
void mock_pose_source_init(mock_pose_source_t *src, int32_t mode);

/* 复位到当前模式首帧，并清空循环计数。 */
void mock_pose_source_reset(mock_pose_source_t *src);

/* 返回该模式一段的总帧数；mode 非法时返回 0。 */
uint32_t mock_pose_source_frame_count(int32_t mode);

/*
 * 生成下一帧。段末自动回绕，因此可无限循环重放。
 * 返回 1 表示 out 已填充，0 表示参数非法（未修改 out）。
 */
uint8_t mock_pose_source_next(mock_pose_source_t *src, pose_frame_t *out);

#ifdef __cplusplus
}
#endif

#endif /* MOCK_POSE_SOURCE_H */
