/*
 * pose_source.h —— 摄像头帧源抽象（由 app_main 实现）
 *
 * 生产者只依赖这个抽象接口，不直接 include 摄像头/BSP 私有头，
 * 保持 UI/评估层与板级采集解耦。
 */
#ifndef POSE_SOURCE_H
#define POSE_SOURCE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 把最新一帧 RGB565LE 快照拷到 dst，返回实际宽高。
 * 返回 1 表示可用；0 表示摄像头未就绪（调用方回退 mock 帧）。
 */
uint8_t pose_source_copy_frame(uint8_t *dst, size_t dst_size,
                               uint16_t *width, uint16_t *height);

/*
 * 非阻塞取帧，专供 ui_task 显示视频：camera task 正忙时立刻返回 0，
 * 调用方保留上一帧画面，绝不阻塞 LVGL 线程。frame_count 可为 NULL。
 */
uint8_t pose_source_try_frame(uint8_t *dst, size_t dst_size,
                              uint16_t *width, uint16_t *height, uint32_t *frame_count);

/*
 * 打开/关闭工厂主屏的摄像头预览渲染。运动页自己画视频时关掉它，
 * 避免 camera task 每帧抢 LVGL 锁、反复 invalidate 一个不可见的画布
 * （这是运动页画面闪烁的主因）。帧快照写入与该开关解耦，关掉不影响取帧。
 */
void pose_source_set_preview(uint8_t enable);

#ifdef __cplusplus
}
#endif

#endif /* POSE_SOURCE_H */
