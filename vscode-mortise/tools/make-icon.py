#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""从零生成扩展图标 icon.svg 与 icon.png（128×128）

沿用旧 icon.png 的设计语言：深色圆角底、青色粗体 M、右下角橙色实心方块（榫头）
同一份几何参数同时驱动 SVG 文本与 PNG 光栅化，两份产物视觉一致：

  · 圆角底：24 半径的圆角方块铺满画布；外圈 5 宽 #1e293b 描边环，内层 #0f172a 填充
  · 青色 M：16 宽、圆头圆角的折线。左竖笔 x=34、右竖笔 x=94，顶部 y=32、底部 y=96，
            中间 V 落到 y=74；笔画占 x 26..102、y 24..104，居中于画布
  · 橙色榫头：24×24 内嵌方块（88..112），左上角压在 M 右竖笔末端上（方块左上越出竖笔
              左缘 2px，不露青边），不贴画布角、不裁圆角

PNG 只用 Python 标准库：手写 IHDR/IDAT/IEND 与 zlib 压缩，8 位 RGBA；
先在 4× 超采样网格（512×512）上逐点判色，再 4×4 盒式平均降采样到 128×128，得到抗锯齿边缘

用法：
  python3 tools/make-icon.py                 # 生成扩展根目录下的 icon.svg 与 icon.png
  python3 tools/make-icon.py --out <目录>    # 写到指定目录（调试用）
"""

import argparse
import struct
import sys
import zlib
from pathlib import Path

# ---------- 几何与配色（改这里就能调整图标，SVG 与 PNG 同步变化） ----------

CANVAS = 128.0                 # 画布边长，对应 SVG viewBox="0 0 128 128"
SUBSAMPLE = 4                  # 超采样倍数：512×512 采样后降采样到 128×128

BG_RADIUS = 24.0               # 圆角底半径
RING_WIDTH = 5.0               # 圆角底外圈描边环宽度

MARK_STROKE = 14.0             # M 的笔画宽度（圆头圆角；按原 icon.png 实测）
MARK_LEFT_X = 33.5             # M 左竖笔中心线（原图青色 x27..40 的中心）
MARK_RIGHT_X = 93.5            # M 右竖笔中心线（原图青色 x87..100 的中心）
MARK_TOP_Y = 36.0              # M 顶部（中心线；原图青色从 y29 起）
MARK_BOTTOM_Y = 93.0           # M 底部（中心线；原图青色到 y100 止）
MARK_VERTEX_Y = 74.0           # M 中间 V 的谷点（原图 V 尖端到 y81）

# 橙色榫头：24×24 **内嵌**方块，不贴画布角 —— 原设计是「小方块压在 M 右下角上」
# 修缺陷：原方块左缘 x=88 比 M 右竖笔左缘 x=86 靠右 2px，竖笔左侧露出青色细边
#（用户肉眼看到的「没盖住」）。左缘移到 86（越到竖笔左缘 86.5 左侧），上缘 88 压住竖笔下端
TENON_SIZE = 24.0
TENON_X = 86.0
TENON_Y = 88.0

COLOR_BACK = (15, 23, 42)      # #0f172a 圆角底填充
COLOR_RING = (30, 41, 59)      # #1e293b 圆角底描边环
COLOR_MARK = (56, 189, 248)    # #38bdf8 青色 M
COLOR_TENON = (245, 158, 11)   # #f59e0b 橙色榫头

HEX_BACK = "#0f172a"
HEX_RING = "#1e293b"
HEX_MARK = "#38bdf8"
HEX_TENON = "#f59e0b"

# M 折线（圆头端点、圆角连接）：底 → 顶 → 中间谷点 → 顶 → 底
MARK_POINTS = (
    (MARK_LEFT_X, MARK_BOTTOM_Y),
    (MARK_LEFT_X, MARK_TOP_Y),
    ((MARK_LEFT_X + MARK_RIGHT_X) / 2.0, MARK_VERTEX_Y),
    (MARK_RIGHT_X, MARK_TOP_Y),
    (MARK_RIGHT_X, MARK_BOTTOM_Y),
)

# M 右竖笔的外接矩形（几何自检用：榫头必须咬住它）
MARK_STEM_RECT = (
    MARK_RIGHT_X - MARK_STROKE / 2.0,
    MARK_TOP_Y - MARK_STROKE / 2.0,
    MARK_RIGHT_X + MARK_STROKE / 2.0,
    MARK_BOTTOM_Y + MARK_STROKE / 2.0,
)

# M 笔画的整体外接范围（粗筛用，由几何参数推导）
MARK_BBOX = (
    MARK_LEFT_X - MARK_STROKE / 2.0,
    MARK_TOP_Y - MARK_STROKE / 2.0,
    MARK_RIGHT_X + MARK_STROKE / 2.0,
    MARK_BOTTOM_Y + MARK_STROKE / 2.0,
)

# 榫头矩形（右缘、下缘正好落在画布右下角）
TENON_RECT = (TENON_X, TENON_Y, TENON_X + TENON_SIZE, TENON_Y + TENON_SIZE)

OVERLAP_MIN_RATIO = 0.15       # 榫头 ∩ 右竖笔 的最低占比要求


# ---------- 几何判定（SVG 与 PNG 共用同一套参数） ----------

def in_rounded_rect(x, y, x0, y0, x1, y1, r):
    """点是否落在圆角矩形内（角部按四分之一圆判定）"""
    if x < x0 or x > x1 or y < y0 or y > y1:
        return False
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def _dist_to_segment(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay
    length2 = dx * dx + dy * dy
    t = 0.0 if length2 == 0 else max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / length2))
    return ((px - (ax + t * dx)) ** 2 + (py - (ay + t * dy)) ** 2) ** 0.5


def in_mark(x, y):
    """点是否落在 M 的描边内（圆头端点与圆角连接等价于「到折线距离 ≤ 半个笔画宽」）"""
    half = MARK_STROKE / 2.0
    x0, y0, x1, y1 = MARK_BBOX   # 笔画外接范围，先做粗筛
    if x < x0 or x > x1 or y < y0 or y > y1:
        return False
    for i in range(len(MARK_POINTS) - 1):
        if _dist_to_segment(x, y, *MARK_POINTS[i], *MARK_POINTS[i + 1]) <= half:
            return True
    return False


def in_tenon(x, y):
    """点是否落在橙色榫头内（内嵌小方块，四角直角，不参与画布圆角裁剪）"""
    x0, y0, x1, y1 = TENON_RECT
    return x0 <= x <= x1 and y0 <= y <= y1


def color_at(x, y):
    """超采样点上的颜色；圆角外返回 None（透明）"""
    if in_tenon(x, y):
        return COLOR_TENON
    if not in_rounded_rect(x, y, 0.0, 0.0, CANVAS, CANVAS, BG_RADIUS):
        return None
    if in_mark(x, y):
        return COLOR_MARK
    if in_rounded_rect(x, y, RING_WIDTH, RING_WIDTH, CANVAS - RING_WIDTH,
                       CANVAS - RING_WIDTH, BG_RADIUS - RING_WIDTH):
        return COLOR_BACK
    return COLOR_RING


# ---------- PNG：4× 超采样 + 4×4 盒式降采样 ----------

def render_rgba():
    """在 4× 网格上按几何判色，再降采样成 128×128 的 RGBA 字节串（按行，无过滤字节）"""
    size = int(CANVAS)
    step = CANVAS / (size * SUBSAMPLE)
    samples = []
    for sy in range(size * SUBSAMPLE):
        y = (sy + 0.5) * step
        row = [color_at((sx + 0.5) * step, y) for sx in range(size * SUBSAMPLE)]
        samples.append(row)

    out = bytearray()
    n = SUBSAMPLE * SUBSAMPLE
    for py in range(size):
        for px in range(size):
            r = g = b = 0
            covered = 0
            for dy in range(SUBSAMPLE):
                row = samples[py * SUBSAMPLE + dy]
                for dx in range(SUBSAMPLE):
                    c = row[px * SUBSAMPLE + dx]
                    if c is not None:
                        r += c[0]
                        g += c[1]
                        b += c[2]
                        covered += 1
            if covered:
                # 覆盖率加权：颜色取已覆盖子样本的均值，alpha 取覆盖比例（等效预乘平均）
                out += bytes((r // covered, g // covered, b // covered,
                              (covered * 255 + n // 2) // n))
            else:
                out += b"\x00\x00\x00\x00"
    return bytes(out)


def _png_chunk(tag, payload):
    return (struct.pack(">I", len(payload)) + tag + payload
            + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF))


def encode_png(rgba, width=128, height=128):
    """把无过滤的 RGBA 行数据编码成 PNG（8 位、颜色类型 6、带 alpha）"""
    stride = width * 4
    # 逐行比较 Sub / Up / None 三种过滤的压缩效果，取最小者；结果确定、可复现
    candidates = []
    for method in (1, 2, 0):
        raw = bytearray()
        prev = bytes(stride)
        for row in range(height):
            line = rgba[row * stride:(row + 1) * stride]
            if method == 0:
                filtered = line
            elif method == 1:      # Sub：与左侧像素求差
                filtered = bytearray(stride)
                for i in range(stride):
                    a = line[i - 4] if i >= 4 else 0
                    filtered[i] = (line[i] - a) & 0xFF
            else:                  # Up：与上一行求差
                filtered = bytes((line[i] - prev[i]) & 0xFF for i in range(stride))
            raw += b"\x00" if method == 0 else (b"\x01" if method == 1 else b"\x02")
            raw += filtered
            prev = line
        candidates.append((len(zlib.compress(bytes(raw), 9)), method, bytes(raw)))
    _size, method, raw = min(candidates, key=lambda item: (item[0], item[1]))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n"
            + _png_chunk(b"IHDR", ihdr)
            + _png_chunk(b"IDAT", zlib.compress(raw, 9))
            + _png_chunk(b"IEND", b"")), method


def decode_png(data):
    """读回 PNG（用于自检）：返回 (宽, 高, 颜色类型, 逐像素 RGBA 字节串)"""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit("错误：icon.png 不是 PNG")
    pos = 8
    idat = bytearray()
    width = height = depth = ctype = 0
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        payload = data[pos + 8:pos + 8 + length]
        if tag == b"IHDR":
            width, height, depth, ctype = struct.unpack(">IIBB", payload[:10])
        elif tag == b"IDAT":
            idat += payload
        pos += 12 + length
    if depth != 8 or ctype != 6:
        raise SystemExit(f"错误：PNG 应为 8 位 RGBA（实为位深 {depth}、颜色类型 {ctype}）")
    raw = zlib.decompress(bytes(idat))
    stride = width * 4
    pixels = bytearray()
    prev = bytearray(stride)
    pos = 0
    for _row in range(height):
        method = raw[pos]
        pos += 1
        line = bytearray(raw[pos:pos + stride])
        pos += stride
        if method == 1:
            for i in range(4, stride):
                line[i] = (line[i] + line[i - 4]) & 0xFF
        elif method == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif method == 3:
            for i in range(stride):
                a = line[i - 4] if i >= 4 else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif method == 4:
            for i in range(stride):
                a = line[i - 4] if i >= 4 else 0
                b = prev[i]
                c = prev[i - 4] if i >= 4 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 0xFF
        pixels += line
        prev = line
    return width, height, ctype, bytes(pixels)


# ---------- SVG：与 PNG 同一套参数，纯手写图形，无字体/外部依赖 ----------

def _num(value):
    """紧凑的数字写法：整数不带小数点"""
    if abs(value - round(value)) < 1e-9:
        return str(int(round(value)))
    return f"{value:.2f}".rstrip("0").rstrip(".")


def build_svg():
    mx = (MARK_LEFT_X + MARK_RIGHT_X) / 2.0
    path = (f"M{_num(MARK_LEFT_X)} {_num(MARK_BOTTOM_Y)}"
            f"V{_num(MARK_TOP_Y)}"
            f"L{_num(mx)} {_num(MARK_VERTEX_Y)}"
            f"L{_num(MARK_RIGHT_X)} {_num(MARK_TOP_Y)}"
            f"V{_num(MARK_BOTTOM_Y)}")
    # 榫头 = 直角小方块（内嵌，不贴画布角，无需圆角裁剪）
    tx0, ty0, tx1, ty1 = TENON_RECT
    lines = [
        '<?xml version="1.0" encoding="UTF-8"?>',
        '<svg xmlns="http://www.w3.org/2000/svg" width="128" height="128"'
        ' viewBox="0 0 128 128" role="img" aria-label="Mortise">',
        "  <title>Mortise</title>",
        f"  <!-- 圆角底：{_num(RING_WIDTH)} 宽描边环 + 内层填充 -->",
        f'  <rect x="0" y="0" width="128" height="128" rx="{_num(BG_RADIUS)}" fill="{HEX_RING}"/>',
        f'  <rect x="{_num(RING_WIDTH)}" y="{_num(RING_WIDTH)}"'
        f' width="{_num(CANVAS - 2 * RING_WIDTH)}" height="{_num(CANVAS - 2 * RING_WIDTH)}"'
        f' rx="{_num(BG_RADIUS - RING_WIDTH)}" fill="{HEX_BACK}"/>',
        f"  <!-- 青色 M：{_num(MARK_STROKE)} 宽圆头圆角折线 -->",
        f'  <path d="{path}" fill="none" stroke="{HEX_MARK}"'
        f' stroke-width="{_num(MARK_STROKE)}" stroke-linecap="round" stroke-linejoin="round"/>',
        f"  <!-- 橙色榫头：{_num(TENON_SIZE)}×{_num(TENON_SIZE)} 内嵌方块，左上角压住 M 右竖笔末端 -->",
        f'  <rect x="{_num(tx0)}" y="{_num(ty0)}" width="{_num(TENON_SIZE)}"'
        f' height="{_num(TENON_SIZE)}" fill="{HEX_TENON}"/>',
        "</svg>",
        "",
    ]
    return "\n".join(lines)


# ---------- 几何自检（512 超采样坐标） ----------

def geometry_report():
    """打印榫头与 M 右竖笔的重叠几何，并断言「明确咬住」且不露青边"""
    scale = SUBSAMPLE
    x0, y0, x1, y1 = MARK_STEM_RECT
    tx0, ty0, tx1, ty1 = TENON_RECT
    overlap_w = max(0.0, min(tx1, x1) - max(tx0, x0))
    overlap_h = max(0.0, min(ty1, y1) - max(ty0, y0))
    overlap = overlap_w * overlap_h
    area = TENON_SIZE * TENON_SIZE
    ratio = overlap / area

    print("几何自检（128 坐标 / 512 超采样坐标）：")
    print(f"  M 右竖笔矩形      x {x0:g}..{x1:g}  y {y0:g}..{y1:g}"
          f"   （512 坐标：x {x0 * scale:g}..{x1 * scale:g}  y {y0 * scale:g}..{y1 * scale:g}）")
    print(f"  榫头方块矩形      x {tx0:g}..{tx1:g}  y {ty0:g}..{ty1:g}"
          f"   （512 坐标：x {tx0 * scale:g}..{tx1 * scale:g}  y {ty0 * scale:g}..{ty1 * scale:g}）")
    print(f"  重叠区域          {overlap_w:g}×{overlap_h:g} = {overlap:g} 平方单位"
          f"；512 坐标 {overlap_w * scale:g}×{overlap_h * scale:g} = {overlap * scale * scale:g} 像素")
    print(f"  重叠占方块面积    {overlap * scale * scale:g}/{area * scale * scale:g}"
          f" = {ratio * 100:.2f}%")

    problems = []
    if ratio < OVERLAP_MIN_RATIO:
        problems.append(f"重叠占比 {ratio * 100:.2f}% 低于要求的 {OVERLAP_MIN_RATIO * 100:.0f}%")
    if tx0 >= x0:
        problems.append(f"方块左缘 x={tx0:g} 未越过竖笔左缘 x={x0:g}，会露出青色细边")
    if ty0 >= y1:
        problems.append(f"方块上缘 y={ty0:g} 不在竖笔下端 y={y1:g} 之上，没有压住笔画末端")
    if tx1 < x1 or ty1 < y1:
        problems.append(f"方块未盖住竖笔右下角（方块右下 {tx1:g},{ty1:g} vs 竖笔右下 {x1:g},{y1:g}）")
    if problems:
        raise SystemExit("错误：榫头几何不合格 —— " + "；".join(problems))
    print("  ✓ 方块左缘在竖笔左缘左侧，上缘在竖笔下端之上，竖笔末端整体被盖住")
    print(f"  ✓ 重叠占比 {ratio * 100:.2f}% ≥ {OVERLAP_MIN_RATIO * 100:.0f}%")
    return ratio


# ---------- PNG 自检 ----------

def check_png(data):
    width, height, ctype, pixels = decode_png(data)

    def px(x, y):
        i = (y * width + x) * 4
        return tuple(pixels[i:i + 4])

    def is_cyan(c):
        return c[3] == 255 and c[2] > 200 and c[0] < 120 and c[1] > 140

    def is_orange(c):
        return c[3] == 255 and c[0] > 200 and 120 < c[1] < 200 and c[2] < 80

    problems = []
    if (width, height) != (128, 128):
        problems.append(f"尺寸应为 128×128，实为 {width}×{height}")
    if ctype != 6:
        problems.append(f"颜色类型应为 6（RGBA），实为 {ctype}")
    for name, (x, y) in {"左上": (0, 0), "右上": (127, 0), "左下": (0, 127), "右下": (127, 127)}.items():
        if px(x, y)[3] != 0:
            problems.append(f"{name}角像素不透明：{px(x, y)}")
    if not is_cyan(px(34, 60)):
        problems.append(f"左竖笔中部不是青色：{px(34, 60)}")
    if not is_orange(px(106, 106)):
        problems.append(f"榫头中心不是橙色：{px(106, 106)}")
    if problems:
        raise SystemExit("错误：icon.png 自检失败 —— " + "；".join(problems))
    print(f"  ✓ PNG {width}×{height}、颜色类型 {ctype}（RGBA）、四角透明、"
          f"M 竖笔处青色 {px(34, 60)}、榫头中心橙色 {px(106, 106)}")


# ---------- 入口 ----------

def main(argv):
    parser = argparse.ArgumentParser(description="生成 icon.svg 与 icon.png（128×128）")
    parser.add_argument("--out", help="输出目录（默认：扩展根目录）")
    args = parser.parse_args(argv)

    root = Path(__file__).resolve().parent.parent
    out_dir = Path(args.out).resolve() if args.out else root
    out_dir.mkdir(parents=True, exist_ok=True)

    ratio = geometry_report()

    svg_path = out_dir / "icon.svg"
    png_path = out_dir / "icon.png"
    svg_text = build_svg()
    png_bytes, filter_method = encode_png(render_rgba())
    svg_path.write_text(svg_text, encoding="utf-8")
    png_path.write_bytes(png_bytes)

    print("产物：")
    print(f"  {svg_path}  {len(svg_text.encode('utf-8'))} 字节")
    print(f"  {png_path}  {len(png_bytes)} 字节（行过滤类型 {filter_method}）")
    print(f"  榫头 ∩ M 右竖笔 = 方块面积的 {ratio * 100:.2f}%")
    check_png(png_bytes)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
