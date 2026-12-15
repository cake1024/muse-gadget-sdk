#!/usr/bin/env python3
# Copyright (c) Meta Platforms, Inc. and affiliates.
# SPDX-License-Identifier: Apache-2.0
"""Generate esp32/components/muse/fonts/muse_font_cjk_noto_tc_28.c:
Noto Sans TC Medium at 28 px, 2 bpp (anti-aliased), covering ASCII, CJK
punctuation, Bopomofo, fullwidth forms, Big5 Level 1 (5,401 Traditional
Chinese), and GB2312 Level 1 (3,755 Simplified Chinese).

Requires Pillow (PIL) and NotoSansTC-Medium.otf (downloaded from
https://github.com/notofonts/noto-cjk if not passed via --font).
"""
import argparse
import os
import urllib.request
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

FONT_URL = "https://github.com/notofonts/noto-cjk/raw/main/Sans/SubsetOTF/TC/NotoSansTC-Medium.otf"


def collect_codepoints():
    cps = set(range(0x20, 0x7F))           # ASCII printable
    cps.update(range(0x3000, 0x3040))      # CJK Symbols and Punctuation
    cps.update(range(0x3105, 0x312A))      # Bopomofo
    cps.update(range(0xFF01, 0xFF5F))      # Fullwidth ASCII variants
    cps.update([
        0x00B0, 0x00B7, 0x00D7, 0x00F7,    # ° · × ÷
        0x2013, 0x2014, 0x2018, 0x2019,    # – — ‘ ’
        0x201C, 0x201D, 0x2022, 0x2026,    # “ ” • …
        0x2103, 0x2109,                    # ℃ ℉
        0xFFE0, 0xFFE1, 0xFFE5,            # ￠ ￡ ￥
    ])
    # Big5 Level 1 (5,401 common Traditional Chinese)
    for hi in range(0xA4, 0xC7):
        for lo in list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF)):
            if hi == 0xC6 and lo > 0x7E:
                continue
            try:
                ch = bytes([hi, lo]).decode("big5")
                if len(ch) == 1 and 0x4E00 <= ord(ch) <= 0x9FFF:
                    cps.add(ord(ch))
            except UnicodeDecodeError:
                pass
    # GB2312 Level 1 (3,755 common Simplified Chinese)
    for hi in range(0xB0, 0xD8):
        for lo in range(0xA1, 0xFF):
            if hi == 0xD7 and lo > 0xF9:
                continue
            try:
                ch = bytes([hi, lo]).decode("gb2312")
                if len(ch) == 1 and 0x4E00 <= ord(ch) <= 0x9FFF:
                    cps.add(ord(ch))
            except UnicodeDecodeError:
                pass
    return sorted(cps)


def pack_2bpp(pixels):
    """Pack grayscale 0..255 pixels into continuous 2-bpp MSB-first bytes."""
    out = bytearray()
    cur = 0
    shift = 6
    for v in pixels:
        q = (v * 3 + 127) // 255
        if q > 3:
            q = 3
        cur |= (q & 3) << shift
        shift -= 2
        if shift < 0:
            out.append(cur)
            cur = 0
            shift = 6
    if shift != 6:
        out.append(cur)
    return bytes(out)


def render_glyph(font, ch):
    adv_px = font.getlength(ch)
    adv_w = max(1, int(round(adv_px * 16)))
    bbox = font.getbbox(ch, anchor="ls")
    if not bbox:
        return adv_w, 0, 0, 0, 0, b""
    x0, y0, x1, y1 = bbox
    w, h = x1 - x0, y1 - y0
    if w <= 0 or h <= 0:
        return adv_w, 0, 0, 0, 0, b""
    # Render into an exact tight canvas at (-x0, -y0) with anchor="ls"
    im = Image.new("L", (w, h), 0)
    draw = ImageDraw.Draw(im)
    draw.text((-x0, -y0), ch, font=font, fill=255, anchor="ls")
    packed = pack_2bpp(im.tobytes())
    ofs_x = x0
    ofs_y = -y1  # LVGL: distance from baseline UP to bottom of glyph box
    return adv_w, w, h, ofs_x, ofs_y, packed


def verify_preview(glyphs_by_cp, bitmaps, line_height, base_line, out_png):
    """Decode the exact generated LVGL bitmap/dsc bytes to visually verify."""
    opa2 = [0, 85, 170, 255]
    img = Image.new("RGB", (466, 220), (0, 0, 0))
    lines = [
        "繁體中文高解析度測試 123",
        "臺灣天氣、聽說、鬱悶、關心！",
        "Hello Muse! 歡迎回來，今天過得",
        "怎麼樣？（測試字型對齊與標點）",
    ]
    baseline_from_top = line_height - base_line
    for li, text in enumerate(lines):
        x = 16
        y = 14 + li * (line_height + 6)
        for ch in text:
            g = glyphs_by_cp.get(ord(ch))
            if not g:
                continue
            bidx, adv_w, bw, bh, ox, oy = g
            gx = x + ox
            gy = y + baseline_from_top - bh - oy
            bit_pos = 0
            for ry in range(bh):
                for rx in range(bw):
                    byte_val = bitmaps[bidx + (bit_pos >> 2)]
                    shift = 6 - 2 * (bit_pos & 3)
                    q = (byte_val >> shift) & 3
                    bit_pos += 1
                    a = opa2[q]
                    if a and 0 <= gx + rx < img.width and 0 <= gy + ry < img.height:
                        img.putpixel((gx + rx, gy + ry), (a * 0xD8 // 255, a * 0xD2 // 255, a))
            x += (adv_w + 8) >> 4
    img.save(out_png)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--font", default="/tmp/NotoSansTC-Medium.otf")
    ap.add_argument("--size", type=int, default=28)
    ap.add_argument("--out", default="esp32/components/muse/fonts/muse_font_cjk_noto_tc_28.c")
    ap.add_argument("--name", default="muse_font_cjk_noto_tc_28")
    ap.add_argument("--preview", default="")
    args = ap.parse_args()

    font_path = Path(args.font)
    if not font_path.exists():
        urllib.request.urlretrieve(FONT_URL, font_path)

    font = ImageFont.truetype(str(font_path), args.size)
    cps = collect_codepoints()

    bitmaps = bytearray()
    glyph_dscs = [(0, 0, 0, 0, 0, 0)]  # id 0 reserved
    valid_cps = []
    glyphs_by_cp = {}

    min_ofs_y = 0
    max_top = 0

    for cp in cps:
        ch = chr(cp)
        adv_w, bw, bh, ox, oy, packed = render_glyph(font, ch)
        if cp != 0x20 and cp != 0x3000 and bw == 0 and bh == 0:
            continue
        bidx = len(bitmaps)
        bitmaps.extend(packed)
        glyph_dscs.append((bidx, adv_w, bw, bh, ox, oy))
        valid_cps.append(cp)
        glyphs_by_cp[cp] = (bidx, adv_w, bw, bh, ox, oy)
        if bh > 0:
            if oy < min_ofs_y:
                min_ofs_y = oy
            if oy + bh > max_top:
                max_top = oy + bh

    # Keep clean line height based on font metrics (clamp outlier marks)
    ascent, descent = font.getmetrics()
    base_line = max(descent, -min_ofs_y)
    # Cap line_height cleanly around ascent + descent (32..36px for 28px Noto TC)
    line_height = max(ascent + base_line, max_top + base_line)
    # Keep tight, pleasant line height matching Noto Sans TC 28px
    if line_height > args.size + 10:
        line_height = args.size + 8
        base_line = max(descent, 6)

    print(f"Glyphs: {len(valid_cps)}, bitmap: {len(bitmaps):,} B ({len(bitmaps)/1024:.1f} KB), "
          f"line_height={line_height}, base_line={base_line} (ascent={ascent}, descent={descent})")

    # Build compact SPARSE_TINY cmaps split into <=65535-span blocks
    blocks = []
    for cp in valid_cps:
        if not blocks or cp - blocks[-1][0] > 60000:
            blocks.append([cp])
        else:
            blocks[-1].append(cp)

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    guard = args.name.upper()

    with out_path.open("w", encoding="utf-8") as f:
        f.write(
            f"/* Generated from NotoSansTC-Medium.otf (SIL OFL 1.1) at {args.size} px, 2 bpp.\n"
            f" * Glyphs: {len(valid_cps)} (ASCII, CJK punct, Bopomofo, Fullwidth, Big5 L1 + GB2312 L1).\n"
            f" */\n"
            f"#include \"lvgl.h\"\n\n"
            f"#ifndef {guard}\n#define {guard} 1\n#endif\n\n"
            f"#if {guard}\n\n"
            f"static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {{\n"
        )
        for i in range(0, len(bitmaps), 16):
            chunk = bitmaps[i:i + 16]
            f.write("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",\n")
        f.write("};\n\nstatic const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {\n")
        for bidx, adv_w, bw, bh, ox, oy in glyph_dscs:
            f.write(
                f"    {{.bitmap_index = {bidx}, .adv_w = {adv_w}, .box_w = {bw}, "
                f".box_h = {bh}, .ofs_x = {ox}, .ofs_y = {oy}}},\n"
            )
        f.write("};\n\n")

        cmap_defs = []
        gid = 1
        for bi, blk in enumerate(blocks):
            rstart = blk[0]
            rlen = blk[-1] - rstart + 1
            if rlen == len(blk):
                # Contiguous FORMAT0_TINY
                cmap_defs.append((rstart, rlen, gid, "NULL", 0, "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY"))
            else:
                uname = f"unicode_list_{bi}"
                f.write(f"static const uint16_t {uname}[] = {{\n")
                rel = [cp - rstart for cp in blk]
                for i in range(0, len(rel), 12):
                    f.write("    " + ", ".join(f"0x{v:x}" for v in rel[i:i + 12]) + ",\n")
                f.write("};\n\n")
                cmap_defs.append((rstart, rlen, gid, uname, len(blk), "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY"))
            gid += len(blk)

        f.write("static const lv_font_fmt_txt_cmap_t cmaps[] = {\n")
        for rstart, rlen, gstart, ulist, llen, ctype in cmap_defs:
            f.write(
                f"    {{\n"
                f"        .range_start = {rstart}, .range_length = {rlen}, .glyph_id_start = {gstart},\n"
                f"        .unicode_list = {ulist}, .glyph_id_ofs_list = NULL, .list_length = {llen},\n"
                f"        .type = {ctype}\n"
                f"    }},\n"
            )
        f.write("};\n\n")
        f.write(
            f"static const lv_font_fmt_txt_dsc_t font_dsc = {{\n"
            f"    .glyph_bitmap = glyph_bitmap,\n"
            f"    .glyph_dsc = glyph_dsc,\n"
            f"    .cmaps = cmaps,\n"
            f"    .kern_dsc = NULL,\n"
            f"    .kern_scale = 0,\n"
            f"    .cmap_num = {len(cmap_defs)},\n"
            f"    .bpp = 2,\n"
            f"    .kern_classes = 0,\n"
            f"    .bitmap_format = 0,\n"
            f"}};\n\n"
            f"const lv_font_t {args.name} = {{\n"
            f"    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,\n"
            f"    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,\n"
            f"    .line_height = {line_height},\n"
            f"    .base_line = {base_line},\n"
            f"    .subpx = LV_FONT_SUBPX_NONE,\n"
            f"    .underline_position = -2,\n"
            f"    .underline_thickness = 2,\n"
            f"    .dsc = &font_dsc,\n"
            f"    .fallback = NULL,\n"
            f"    .user_data = NULL,\n"
            f"}};\n\n"
            f"#endif\n"
        )

    if args.preview:
        verify_preview(glyphs_by_cp, bitmaps, line_height, base_line, args.preview)
        print(f"Wrote verification preview: {args.preview}")
    print(f"Wrote {out_path}")


if __name__ == "__main__":
    main()
