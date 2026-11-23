/* ui_font_cjk20.h —— 项目专用中文字库（tools/gen_font.py 生成，20 px, 4bpp）
 * 仅包含 ui_strings.h 用到的字符，避免 LVGL 内置 CJK 字体缺字（方框）。
 * 修改文案后请重跑 tools/gen_font.py，勿手改本文件。 */
#ifndef UI_FONT_CJK20_H
#define UI_FONT_CJK20_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_font_t ui_font_cjk20;

#ifdef __cplusplus
}
#endif

#endif /* UI_FONT_CJK20_H */
