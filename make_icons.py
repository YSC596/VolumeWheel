#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
生成 VolumeWheel 的图标资源：
  VolumeWheel.ico         —— 框内滚轮版：喇叭 + 声波 + 音量条
  VolumeWheel_Global.ico  —— 全局版：同上 + 外圈蓝色光环（表示桌面全局生效）

与卡片 UI 同一套配色，4x 超采样抗锯齿，输出 16/24/32/48/64/128/256 多尺寸 ICO。
ICO 内每个条目都是 32bpp BGRA DIB（含 AND mask），兼容性最好，
也可直接被 windres / Visual Studio 资源编译器读取。
"""
from PIL import Image, ImageDraw
import struct, os

OUT = os.path.dirname(os.path.abspath(__file__))
# 只做到 64：256px 的 32bpp DIB 单个就 256KB，会把 11KB 的 EXE 撑成 385KB。
# 图标是简洁几何风，系统「超大图标」视图放大 64px 也足够清晰。
SIZES = [16, 24, 32, 48, 64]
SS = 4                      # 超采样倍率

BG_TOP    = (36, 40, 52)
BG_BOTTOM = (22, 24, 32)
EDGE      = (74, 80, 96)
FG        = (232, 238, 248)
BLUE      = (96, 182, 255)
TRACK     = (72, 76, 88)
BLUE_DIM  = (48, 104, 160)


def rounded(draw, box, r, fill, outline=None, width=1):
    draw.rounded_rectangle(box, radius=r, fill=fill, outline=outline, width=width)


def draw_base(global_ver: bool) -> Image.Image:
    """在 256*SS 的画布上绘制，最后缩回 256。"""
    N = 256 * SS
    im = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    s = lambda v: int(v * SS)

    # --- 背景：圆角深卡片 + 轻微竖向渐变 ---
    grad = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    gd = ImageDraw.Draw(grad)
    for y in range(N):
        t = y / max(1, N - 1)
        c = tuple(int(BG_TOP[i] * (1 - t) + BG_BOTTOM[i] * t) for i in range(3)) + (255,)
        gd.line([(0, y), (N, y)], fill=c)
    mask = Image.new("L", (N, N), 0)
    ImageDraw.Draw(mask).rounded_rectangle(
        (s(6), s(6), s(250), s(250)), radius=s(54), fill=255)
    im.paste(grad, (0, 0), mask)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((s(6), s(6), s(250), s(250)), radius=s(54),
                        outline=EDGE + (255,), width=s(3))

    # --- 全局版：外圈蓝色光环（表示「桌面任意位置都生效」） ---
    if global_ver:
        d.rounded_rectangle((s(15), s(15), s(241), s(241)), radius=s(46),
                            outline=BLUE + (255,), width=s(5))
        # 右上角小蓝点：表示「桌面任意位置也生效」，不压住底部音量条
        d.ellipse((s(202), s(40), s(220), s(58)), fill=BLUE + (255,))

    # --- 喇叭：方形 + 梯形 ---
    d.rounded_rectangle((s(44), s(108), s(74), s(148)), radius=s(6), fill=FG + (255,))
    d.polygon([(s(74), s(108)), (s(112), s(78)), (s(112), s(178)), (s(74), s(148))],
              fill=FG + (255,))

    # --- 声波：两段蓝色圆弧，中心右移避开喇叭边缘 ---
    cx = 130
    for r, w in ((28, 9), (46, 9)):
        d.arc((s(cx - r), s(128 - r), s(cx + r), s(128 + r)),
              start=-54, end=54, fill=BLUE + (255,), width=s(w))
    # 内侧短弧，增强「音量」识别
    d.arc((s(cx - 15), s(128 - 15), s(cx + 15), s(128 + 15)),
          start=-48, end=48, fill=BLUE_DIM + (255,), width=s(6))

    # --- 底部音量条：与卡片里的进度条一致 ---
    bx0, bx1, by0, by1 = s(40), s(216), s(196), s(208)
    rounded(d, (bx0, by0, bx1, by1), s(6), TRACK + (255,))
    fw = bx0 + int((bx1 - bx0) * 0.68)
    rounded(d, (bx0, by0, fw, by1), s(6), BLUE + (255,))
    # 条上的圆点把手
    cx, cy = fw, (by0 + by1) // 2
    d.ellipse((cx - s(9), cy - s(9), cx + s(9), cy + s(9)), fill=(196, 226, 255, 255))

    return im.resize((256, 256), Image.LANCZOS)


def icon_dib(img: Image.Image) -> bytes:
    """把一张 RGBA 图转成 ICO 条目用的 32bpp BGRA DIB（含 1bpp AND mask）。"""
    w, h = img.size
    rgba = img.convert("RGBA")
    rows = []
    for y in range(h - 1, -1, -1):          # DIB 自下而上
        row = bytearray()
        for x in range(w):
            r, g, b, a = rgba.getpixel((x, y))
            row += bytes((b, g, r, a))      # BGRA
        rows.append(bytes(row))

    # AND mask：每行按 4 字节对齐的 1bpp，alpha=0 的像素置 1
    mask_rows = []
    stride = ((w + 31) // 32) * 4
    for y in range(h - 1, -1, -1):
        m = bytearray(stride)
        for x in range(w):
            if rgba.getpixel((x, y))[3] == 0:
                m[x >> 3] |= 0x80 >> (x & 7)
        mask_rows.append(bytes(m))

    bih = struct.pack("<IiiHHIIiiII",
                      40, w, h * 2, 1, 32, 0,
                      w * h * 4 + len(mask_rows) * stride, 0, 0, 0, 0)
    return bih + b"".join(rows) + b"".join(mask_rows)


def write_ico(path: str, base: Image.Image):
    entries, blobs = [], []
    for sz in SIZES:
        img = base.resize((sz, sz), Image.LANCZOS) if sz != 256 else base
        blobs.append(icon_dib(img))
    # ICONDIR + ICONDIRENTRY[]
    out = bytearray(struct.pack("<HHH", 0, 1, len(SIZES)))
    offset = 6 + 16 * len(SIZES)
    for sz, blob in zip(SIZES, blobs):
        b = 0 if sz >= 256 else sz
        out += struct.pack("<BBBBHHII", b, b, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    for blob in blobs:
        out += blob
    with open(path, "wb") as f:
        f.write(out)
    return sum(len(b) for b in blobs)


def main():
    for name, is_global in (("VolumeWheel", False), ("VolumeWheel_Global", True)):
        base = draw_base(is_global)
        ico = os.path.join(OUT, name + ".ico")
        png = os.path.join(OUT, name + "_icon_preview.png")
        total = write_ico(ico, base)
        base.save(png)
        print(f"{os.path.basename(ico):28s} {os.path.getsize(ico):7d} B "
              f"({len(SIZES)} sizes, DIB {total} B)  preview: {os.path.basename(png)}")


if __name__ == "__main__":
    main()
