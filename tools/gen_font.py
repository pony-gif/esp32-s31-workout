"""
gen_font.py —— 生成项目专用中文字库 ui/ui_font_cjk20.c/.h

背景：LVGL 内置的 SourceHanSansSC_16_CJK 只含 1187 个常用字，
ui_strings.h 需要的 230 个汉字里有 99 个没有字形（显示成方框）。
本脚本用 PIL 从仓库自带的完整思源黑体渲染出「只包含项目实际用到字符」的字库：
  - 20px，4bpp（16 级灰阶），342 字符（ASCII 95 + 中文 247），位图约 50KB
  - 自动扫描 ui/ui_strings.h，文案改了重跑本脚本即可，不会再有方框

用法（Windows，用 IDF 自带 python，它带 PIL）：
  C:\\Espressif\\tools\\python\\master\\venv\\Scripts\\python.exe tools\\gen_font.py
"""
import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
OTF = os.path.join(ROOT, r'managed_components\lvgl__lvgl\scripts\built_in_font\SourceHanSansSC-Normal.otf')
STRH = os.path.join(ROOT, r'ui\ui_strings.h')
OUT_C = os.path.join(ROOT, r'ui\ui_font_cjk20.c')
OUT_H = os.path.join(ROOT, r'ui\ui_font_cjk20.h')

SIZE = 20      # 字号（px）
BPP = 4        # 4bpp 抗锯齿

# ---- 1) 字符集：ASCII 可见字符 + ui_strings.h 里所有非 ASCII 字符 + 常用标点 ----
chars = set(chr(c) for c in range(32, 127))
with open(STRH, encoding='utf-8') as f:
    src = f.read()
chars |= set(ch for ch in src if ord(ch) > 0x7F)
chars |= set('，。：？！、·—…％')
chars = sorted(chars, key=ord)

font = ImageFont.truetype(OTF, SIZE)
ascent, descent = font.getmetrics()
line_height = SIZE + descent   # 紧凑行高：20px 字形刚好填满高度 26 的 label
# LVGL 字形顶位置 = line_height - base_line - ascent（相对 label 顶部）。
# 这里取 +1 → 字形顶 = -1px（汉字字形顶部本身有 1~2px 空白，不会被裁），
# 相比最初的 base_line=descent 是净下移 3px（用户实测反馈：下移 5px 太多，回退 2px）。
# 微调方法：改这个常量即可（越大文字越靠上）。当前 1 → base_line=3。
base_line = line_height - ascent + 1
if base_line < 0:
    base_line = 0

glyphs = []          # (unicode, adv_w, box_w, box_h, ofs_x, ofs_y, byte_index)
bitmap = bytearray()

for ch in chars:
    cu = ord(ch)
    try:
        adv = font.getlength(ch)
    except Exception:
        adv = float(SIZE)
    adv_w = int(round(adv * 16.0))
    # 关键：把字符画到「文本原点 (0,0) = ascender 顶部」的画布上，再取画布 bbox，
    # 得到的是相对文本原点的绝对坐标 —— 这才是 LVGL ofs_y 需要的值。
    # （font.getmask() 的 bbox 是相对字形自身的，像「一」这种居中矮字形会算错、被画到顶部）
    canvas = Image.new('L', (SIZE + 16, ascent + descent + 4), 0)
    ImageDraw.Draw(canvas).text((0, 0), ch, font=font, fill=255)
    bb = canvas.getbbox()
    if bb is None:
        glyphs.append((cu, adv_w, 0, 0, 0, 0, len(bitmap)))
        continue
    img = canvas.crop(bb)
    bw, bh = img.size
    ofs_x = bb[0]
    ofs_y = ascent - bb[3]     # LVGL 约定：基线到字形 box 底部的偏移
    px = []
    for y in range(bh):
        for x in range(bw):
            v = img.getpixel((x, y)) * 15 // 255
            # 极细笔画（如「一」）抗锯齿后单像素值可能只有 1~3，抬到 4 保证可见
            if v == 0 and img.getpixel((x, y)) >= 24:
                v = 4
            px.append(v)
    idx = len(bitmap)
    for i in range(0, len(px), 2):
        hi = px[i] & 0x0F
        lo = (px[i + 1] & 0x0F) if (i + 1) < len(px) else 0
        bitmap.append((hi << 4) | lo)
    glyphs.append((cu, adv_w, bw, bh, ofs_x, ofs_y, idx))
    if ch in ('一', '二', '三', '—'):
        with open(os.path.join(os.environ['TEMP'], 'glyph_one.txt'), 'a', encoding='utf-8') as g:
            g.write('U+%04X box=%dx%d ofs=(%d,%d) adv=%d px=%s\n'
                    % (cu, bw, bh, ofs_x, ofs_y, adv_w, px))

# ---- 2) 头文件 ----
with open(OUT_H, 'w', encoding='utf-8', newline='\n') as f:
    f.write('/* ui_font_cjk20.h —— 项目专用中文字库（tools/gen_font.py 生成，%d px, %dbpp）\n' % (SIZE, BPP))
    f.write(' * 仅包含 ui_strings.h 用到的字符，避免 LVGL 内置 CJK 字体缺字（方框）。\n')
    f.write(' * 修改文案后请重跑 tools/gen_font.py，勿手改本文件。 */\n')
    f.write('#ifndef UI_FONT_CJK20_H\n#define UI_FONT_CJK20_H\n\n#include "lvgl.h"\n\n')
    f.write('#ifdef __cplusplus\nextern "C" {\n#endif\n\n')
    f.write('extern const lv_font_t ui_font_cjk20;\n\n')
    f.write('#ifdef __cplusplus\n}\n#endif\n\n#endif /* UI_FONT_CJK20_H */\n')

# ---- 3) 字库 C 文件 ----
with open(OUT_C, 'w', encoding='utf-8', newline='\n') as f:
    f.write('/* ui_font_cjk20.c —— 由 tools/gen_font.py 生成，勿手改\n')
    f.write(' * 字符数 %d，bpp %d，line_height %d，base_line %d，bitmap %d bytes */\n\n'
            % (len(glyphs), BPP, line_height, base_line, len(bitmap)))
    f.write('#include "ui_font_cjk20.h"\n\n')

    f.write('static const uint8_t glyph_bitmap[] = {\n')
    line = '    '
    for i, b in enumerate(bitmap):
        line += '0x%02x,' % b
        if (i + 1) % 16 == 0:
            f.write(line + '\n')
            line = '    '
    if line.strip():
        f.write(line + '\n')
    f.write('};\n\n')

    f.write('static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {\n')
    f.write('    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,\n')
    for (cu, adv_w, bw, bh, ox, oy, idx) in glyphs:
        f.write('    {.bitmap_index = %d, .adv_w = %d, .box_w = %d, .box_h = %d, .ofs_x = %d, .ofs_y = %d},\n'
                % (idx, adv_w, bw, bh, ox, oy))
    f.write('};\n\n')

    base = 32
    f.write('static const uint16_t unicode_list_0[] = {\n')
    line = '    '
    for i, (cu, *_rest) in enumerate(glyphs):
        line += '0x%04x,' % (cu - base)
        if (i + 1) % 12 == 0:
            f.write(line + '\n')
            line = '    '
    if line.strip():
        f.write(line + '\n')
    f.write('};\n\n')

    f.write('static const lv_font_fmt_txt_cmap_t cmaps[] = {\n')
    f.write('    {\n')
    f.write('        .range_start = %d, .range_length = %d, .glyph_id_start = 1,\n' % (base, 40960))
    f.write('        .unicode_list = unicode_list_0, .glyph_id_ofs_list = NULL,\n')
    f.write('        .list_length = %d, .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY\n' % len(glyphs))
    f.write('    }\n};\n\n')

    f.write('#if LV_VERSION_CHECK(8, 0, 0)\n')
    f.write('static lv_font_fmt_txt_glyph_cache_t cache;\n')
    f.write('static const lv_font_fmt_txt_dsc_t font_dsc = {\n')
    f.write('#else\nstatic lv_font_fmt_txt_dsc_t font_dsc = {\n#endif\n')
    f.write('    .glyph_bitmap = glyph_bitmap,\n')
    f.write('    .glyph_dsc = glyph_dsc,\n')
    f.write('    .cmaps = cmaps,\n')
    f.write('    .kern_dsc = NULL,\n')
    f.write('    .kern_scale = 0,\n')
    f.write('    .cmap_num = 1,\n')
    f.write('    .bpp = %d,\n' % BPP)
    f.write('    .kern_classes = 0,\n')
    f.write('    .bitmap_format = 0,\n')
    f.write('#if LV_VERSION_CHECK(8, 0, 0)\n    .cache = &cache\n#endif\n};\n\n')

    f.write('const lv_font_t ui_font_cjk20 = {\n')
    f.write('    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,\n')
    f.write('    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,\n')
    f.write('    .line_height = %d,\n' % line_height)
    f.write('    .base_line = %d,\n' % base_line)
    f.write('    .subpx = LV_FONT_SUBPX_NONE,\n')
    f.write('    .underline_position = -2,\n')
    f.write('    .underline_thickness = 1,\n')
    f.write('    .dsc = &font_dsc\n};\n')

print('generated: %d glyphs, %d bytes bitmap, line_height=%d base_line=%d'
      % (len(glyphs), len(bitmap), line_height, base_line))