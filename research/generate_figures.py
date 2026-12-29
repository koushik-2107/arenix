#!/usr/bin/env python3
"""Generate IEEE-calibrated, compact, high-legibility quantitative charts
(2x LANCZOS supersampled) for single-row multi-panel placement.

All numeric values come strictly from verified host measurements:
  - 13th Gen Intel Core i7-13620H (10C/16T, hybrid 6P+4E)
  - Linux 6.8.0-138-generic, GCC 13.3.0 (-std=c++20, Release)
  - 1 warmup + 7 measured reps (50k iters, geometric2x, median ns/op)
"""

from pathlib import Path
import shutil
import numpy as np
from PIL import Image, ImageDraw, ImageFont

OUT = Path(__file__).resolve().parent / "figures"
OUT.mkdir(parents=True, exist_ok=True)
REPO = Path(__file__).resolve().parents[1]

S = 2  # 2x supersampling
W, H = 1200, 680  # ~1.76:1 matches trimmed fig0/fig1/fig6 for uniform single-row alignment

BG = "#ffffff"
CARD = "#f8fafc"
CARD_EDGE = "#cbd5e1"
GRID = "#e2e8f0"
INK = "#0f172a"
INK2 = "#334155"
INK3 = "#475569"

BLUE_TOP, BLUE_BOT = (37, 99, 235), (29, 78, 216)
CYAN_TOP, CYAN_BOT = (14, 165, 233), (2, 132, 199)
TEAL_TOP, TEAL_BOT = (20, 184, 166), (15, 118, 110)
AMBER_TOP, AMBER_BOT = (245, 158, 11), (217, 119, 6)
ROSE_TOP, ROSE_BOT = (244, 63, 94), (190, 18, 60)
SLATE_TOP, SLATE_BOT = (148, 163, 184), (100, 116, 139)
VIOLET_TOP, VIOLET_BOT = (139, 92, 246), (109, 40, 217)

BLUE = "#1d4ed8"
CYAN = "#0284c7"
TEAL = "#0f766e"
AMBER = "#b45309"
ROSE = "#be123c"
GREEN_BG = "#dcfce7"
GREEN_INK = "#166534"


def font(size: int, bold: bool = False, mono: bool = False) -> ImageFont.FreeTypeFont:
    sz = size * S
    if mono:
        path = (
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
            if bold
            else "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
        )
    else:
        path = (
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
            if bold
            else "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
        )
    if Path(path).exists():
        return ImageFont.truetype(path, sz)
    return ImageFont.load_default()


def hex_rgb(h: str):
    h = h.lstrip("#")
    return tuple(int(h[i : i + 2], 16) for i in (0, 2, 4))


def vgrad_bar(img: Image.Image, box, top_rgb, bot_rgb, radius=6):
    x0, y0, x1, y1 = [int(v) for v in box]
    w, h = x1 - x0, y1 - y0
    if w <= 0 or h <= 0:
        return
    arr = np.zeros((h, w, 4), dtype=np.uint8)
    t = np.linspace(0.0, 1.0, h)[:, None]
    for c in range(3):
        arr[:, :, c] = np.clip(top_rgb[c] * (1.0 - t) + bot_rgb[c] * t, 0, 255).astype(np.uint8)
    arr[:, :, 3] = 255
    grad = Image.fromarray(arr)
    mask = Image.new("L", (w, h), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w, h + radius * 2 * S], radius=radius * S, fill=255)
    img.paste(grad, (x0, y0), mask)


def hgrad_bar(img: Image.Image, box, left_rgb, right_rgb, radius=6):
    x0, y0, x1, y1 = [int(v) for v in box]
    w, h = x1 - x0, y1 - y0
    if w <= 0 or h <= 0:
        return
    arr = np.zeros((h, w, 4), dtype=np.uint8)
    t = np.linspace(0.0, 1.0, w)[None, :]
    for c in range(3):
        arr[:, :, c] = np.clip(left_rgb[c] * (1.0 - t) + right_rgb[c] * t, 0, 255).astype(np.uint8)
    arr[:, :, 3] = 255
    grad = Image.fromarray(arr)
    mask = Image.new("L", (w, h), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w, h], radius=radius * S, fill=255)
    img.paste(grad, (x0, y0), mask)


def new_canvas(title: str, badge_text: str = "", badge_color: str = TEAL):
    img = Image.new("RGBA", (W * S, H * S), (255, 255, 255, 255))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([24 * S, 18 * S, 32 * S, 54 * S], radius=4 * S, fill=BLUE)
    d.text((44 * S, 20 * S), title, font=font(27, True), fill=INK)
    if badge_text:
        f = font(19, True)
        tw = d.textlength(badge_text, font=f)
        bx1 = (W - 24) * S
        bx0 = bx1 - tw - 28 * S
        d.rounded_rectangle([bx0, 17 * S, bx1, 55 * S], radius=10 * S, fill=GREEN_BG)
        d.text((bx0 + 14 * S, 25 * S), badge_text, font=f, fill=badge_color)
    return img, d


def legend_row(d: ImageDraw.ImageDraw, items, x: int = 26, y: int = 68, gap: int = 28):
    cx = x * S
    cy = y * S
    f = font(18, True)
    for label, color, kind in items:
        if kind == "box":
            d.rounded_rectangle([cx, cy + 2 * S, cx + 18 * S, cy + 20 * S], radius=4 * S, fill=color)
            cx += 25 * S
        else:
            d.line([(cx, cy + 11 * S), (cx + 28 * S, cy + 11 * S)], fill=color, width=5 * S)
            d.ellipse([cx + 9 * S, cy + 6 * S, cx + 19 * S, cy + 16 * S], fill=color, outline=BG, width=2 * S)
            cx += 35 * S
        d.text((cx, cy), label, font=f, fill=INK2)
        cx += int(d.textlength(label, font=f)) + gap * S


def card(d: ImageDraw.ImageDraw, box):
    x0, y0, x1, y1 = [int(v * S) for v in box]
    d.rounded_rectangle([x0, y0, x1, y1], radius=14 * S, fill=CARD, outline=CARD_EDGE, width=2 * S)


def save_hi(img: Image.Image, name: str):
    out = img.convert("RGB").resize((W, H), Image.LANCZOS)
    out.save(OUT / name, "PNG", optimize=True)


def smooth_curve(pts, samples=22):
    out = []
    n = len(pts)
    for i in range(n - 1):
        p0, p1 = pts[max(0, i - 1)], pts[i]
        p2, p3 = pts[i + 1], pts[min(n - 1, i + 2)]
        lo_y, hi_y = min(p1[1], p2[1]), max(p1[1], p2[1])
        for s in range(samples):
            t = s / samples
            t2, t3 = t * t, t * t * t
            x = 0.5 * ((2 * p1[0]) + (-p0[0] + p2[0]) * t + (2 * p0[0] - 5 * p1[0] + 4 * p2[0] - p3[0]) * t2 + (-p0[0] + 3 * p1[0] - 3 * p2[0] + p3[0]) * t3)
            y = 0.5 * ((2 * p1[1]) + (-p0[1] + p2[1]) * t + (2 * p0[1] - 5 * p1[1] + 4 * p2[1] - p3[1]) * t2 + (-p0[1] + 3 * p1[1] - 3 * p2[1] + p3[1]) * t3)
            out.append((x, max(lo_y, min(hi_y, y))))
    out.append(pts[-1])
    return out


def fig2_before_after():
    img, d = new_canvas("Before vs. After Refactoring (ns/op)", "Up to −65.5%", GREEN_INK)
    legend_row(
        d,
        [
            ("Before (pointer chase)", "#94a3b8", "box"),
            ("After (inline cur_/end_ + O(1) rollback)", BLUE, "box"),
        ],
    )
    panels = [
        ("Default Telemetry", [("A", 2.79, 1.69), ("B", 4.01, 1.68), ("C", 5.52, 2.38), ("D", 1.94, 1.68), ("E", 3.30, 2.99), ("F", 3.12, 2.47)], 6.6, 22),
        ("ARENIX_MINIMAL_STATS=ON", [("A", 2.27, 0.97), ("B", 1.74, 0.60), ("C", 2.45, 1.62), ("D", 1.66, 0.60), ("E", 2.71, 1.39), ("F", 2.65, 1.80)], 3.3, 610),
    ]
    pw = 568
    for ptitle, rows, maxY, xoff in panels:
        card(d, (xoff, 108, xoff + pw, 658))
        d.text(((xoff + 22) * S, 122 * S), ptitle, font=font(22, True), fill=INK)
        padL, padR, padT, padB = (xoff + 68) * S, (xoff + pw - 20) * S, 174 * S, 574 * S
        innerW, innerH = padR - padL, padB - padT
        for t in range(0, 5):
            val = (maxY / 4.0) * t
            y = padB - (val / maxY) * innerH
            d.line([(padL, y), (padR, y)], fill=GRID, width=(2 if t == 0 else 1) * S)
            lbl = f"{val:.1f}"
            d.text((padL - d.textlength(lbl, font=font(17, False, True)) - 9 * S, y - 10 * S), lbl, font=font(17, False, True), fill=INK3)

        gw = innerW / len(rows)
        bw, gap = 28 * S, 6 * S
        for idx, (wid, bef, aft) in enumerate(rows):
            gx = padL + idx * gw + gw / 2
            bx1, bx2 = gx - bw - gap / 2, gx + gap / 2
            h1, h2 = (bef / maxY) * innerH, (aft / maxY) * innerH
            vgrad_bar(img, (bx1, padB - h1, bx1 + bw, padB), SLATE_TOP, SLATE_BOT, radius=5)
            vgrad_bar(img, (bx2, padB - h2, bx2 + bw, padB), BLUE_TOP, BLUE_BOT, radius=5)
            d = ImageDraw.Draw(img)
            t1, t2 = f"{bef:.2f}", f"{aft:.2f}"
            d.text((bx1 + bw / 2 - d.textlength(t1, font=font(13, True)) / 2, padB - h1 - 22 * S), t1, font=font(13, True), fill=INK2)
            d.text((bx2 + bw / 2 - d.textlength(t2, font=font(13, True)) / 2, padB - h2 - 22 * S), t2, font=font(13, True), fill=BLUE)
            d.text((gx - d.textlength(wid, font=font(20, True)) / 2, padB + 10 * S), wid, font=font(20, True), fill=INK)
            pct = abs((aft - bef) / bef) * 100.0
            plbl = f"-{pct:.1f}%"
            pw_b = d.textlength(plbl, font=font(13, True)) + 10 * S
            d.rounded_rectangle([gx - pw_b / 2, padB + 40 * S, gx + pw_b / 2, padB + 66 * S], radius=8 * S, fill=GREEN_BG)
            d.text((gx - pw_b / 2 + 5 * S, padB + 45 * S), plbl, font=font(13, True), fill=GREEN_INK)

    save_hi(img, "fig2_before_after.png")


def fig3_latency_af():
    img, d = new_canvas("Workloads A–F Latency (ns/op)", "6/6 vs std::pmr", GREEN_INK)
    legend_row(
        d,
        [
            ("MinimalStats", BLUE, "box"),
            ("Default", CYAN, "box"),
            ("std::pmr", AMBER, "box"),
            ("malloc+free", ROSE, "box"),
        ],
        gap=26,
    )
    data = [
        ("WL-A", 0.97, 1.69, 3.59, 26.04, "3.7×"),
        ("WL-B", 0.60, 1.68, 1.56, 10.12, "2.6×"),
        ("WL-C", 1.62, 2.38, 7.88, 30.71, "4.9×"),
        ("WL-D", 0.60, 1.68, 1.57, 10.05, "2.6×"),
        ("WL-E*", 1.39, 2.99, 2.43, 9.29, "1.8×"),
        ("WL-F", 1.80, 2.47, 8.05, 30.15, "4.5×"),
    ]
    card(d, (22, 108, W - 22, 658))
    padL, padR, padT, padB = 96 * S, (W - 44) * S, 150 * S, 536 * S
    innerW, innerH = padR - padL, padB - padT
    maxY = 35.0
    for t in range(0, 8):
        val = t * 5.0
        y = padB - (val / maxY) * innerH
        d.line([(padL, y), (padR, y)], fill=GRID, width=(2 if t == 0 else 1) * S)
        lbl = f"{int(val)}"
        d.text((padL - d.textlength(lbl, font=font(19, False, True)) - 12 * S, y - 11 * S), lbl, font=font(19, False, True), fill=INK3)

    gw = innerW / len(data)
    bw, gap = 34 * S, 6 * S
    totalBW = 4 * bw + 3 * gap
    grads = [(BLUE_TOP, BLUE_BOT), (CYAN_TOP, CYAN_BOT), (AMBER_TOP, AMBER_BOT), (ROSE_TOP, ROSE_BOT)]
    for idx, (wid, v1, v2, v3, v4, badge) in enumerate(data):
        gx = padL + idx * gw + gw / 2
        sx = gx - totalBW / 2
        if idx % 2 == 0:
            d.rounded_rectangle([gx - totalBW / 2 - 10 * S, padT - 12 * S, gx + totalBW / 2 + 10 * S, padB], radius=10 * S, fill="#f1f5f9")
        for si, val in enumerate([v1, v2, v3, v4]):
            bh = max(5 * S, (val / maxY) * innerH)
            bx = sx + si * (bw + gap)
            vgrad_bar(img, (bx, padB - bh, bx + bw, padB), grads[si][0], grads[si][1], radius=5)
            d = ImageDraw.Draw(img)
            vt = f"{val + 0.05:.1f}" if val >= 10 else f"{val:.2f}"
            if val >= 10:
                vt = f"{int(val * 10 + 0.5) / 10.0:.1f}"
            d.text((bx + bw / 2 - d.textlength(vt, font=font(14, True)) / 2, padB - bh - 22 * S), vt, font=font(14, True), fill=BLUE if si == 0 else INK2)
        d.text((gx - d.textlength(wid, font=font(21, True)) / 2, padB + 12 * S), wid, font=font(21, True), fill=INK)
        bwd = d.textlength(badge, font=font(16, True)) + 18 * S
        d.rounded_rectangle([gx - bwd / 2, padB + 42 * S, gx + bwd / 2, padB + 70 * S], radius=10 * S, fill=GREEN_BG)
        d.text((gx - bwd / 2 + 9 * S, padB + 47 * S), badge, font=font(16, True), fill=GREEN_INK)

    d.text((40 * S, 626 * S), "*WL-E compares heap-backed Arenix vs. stack-backed 512 B std::pmr.", font=font(16, False), fill=INK3)
    save_hi(img, "fig3_latency_af.png")


def fig4_speedup_heatmap():
    img, d = new_canvas("Relative Speedup Ratios (higher is better)", "Max 26.9×", GREEN_INK)
    legend_row(
        d,
        [
            ("MinimalStats", BLUE, "box"),
            ("Default telemetry", CYAN, "box"),
            ("1.0× Parity", ROSE, "line"),
        ],
    )
    rows = [
        ("WL-A", 3.70, 2.22, 26.9, 16.4),
        ("WL-B", 2.60, 0.93, 16.9, 6.0),
        ("WL-C", 4.86, 3.35, 18.9, 13.1),
        ("WL-D", 2.62, 0.94, 16.8, 6.0),
        ("WL-E", 1.75, 0.86, 6.7, 3.0),
        ("WL-F", 4.47, 3.19, 16.8, 12.2),
    ]
    panels = [
        ("vs. std::pmr", 22, 6.0, 1, 2),
        ("vs. glibc malloc+free", 610, 32.0, 3, 4),
    ]
    pw = 568
    for ptitle, xoff, maxX, i_min, i_def in panels:
        card(d, (xoff, 108, xoff + pw, 658))
        d.text(((xoff + 24) * S, 122 * S), ptitle, font=font(23, True), fill=INK)
        padL, padR, padT, padB = (xoff + 92) * S, (xoff + pw - 74) * S, 168 * S, 600 * S
        innerW = padR - padL
        step = 1.0 if maxX <= 6.0 else 8.0
        for t in range(int(maxX / step) + 1):
            val = t * step
            x = padL + (val / maxX) * innerW
            d.line([(x, padT), (x, padB)], fill=GRID, width=(2 if t == 0 else 1) * S)
            lbl = f"{val:.0f}×"
            d.text((x - d.textlength(lbl, font=font(17, False, True)) / 2, padB + 10 * S), lbl, font=font(17, False, True), fill=INK3)
        px = padL + (1.0 / maxX) * innerW
        for yy in range(int(padT), int(padB), 18 * S):
            d.line([(px, yy), (px, min(padB, yy + 10 * S))], fill=ROSE, width=3 * S)
        rh = (padB - padT) / len(rows)
        for i, row in enumerate(rows):
            cy = padT + i * rh + rh / 2
            d.text(((xoff + 20) * S, cy - 12 * S), row[0], font=font(19, True), fill=INK)
            v1, v2 = row[i_min], row[i_def]
            w1, w2 = (v1 / maxX) * innerW, (v2 / maxX) * innerW
            hgrad_bar(img, (padL, cy - 23 * S, padL + w1, cy - 2 * S), BLUE_TOP, (59, 130, 246), radius=5)
            hgrad_bar(img, (padL, cy + 3 * S, padL + w2, cy + 24 * S), CYAN_TOP, (56, 189, 248), radius=5)
            d = ImageDraw.Draw(img)
            fmt = "{:.2f}×" if maxX <= 6 else "{:.1f}×"
            d.text((padL + w1 + 8 * S, cy - 22 * S), fmt.format(v1), font=font(17, True), fill=BLUE)
            d.text((padL + w2 + 8 * S, cy + 4 * S), fmt.format(v2), font=font(17, True), fill=CYAN)

    save_hi(img, "fig4_speedup_heatmap.png")


def fig5_multicore_g():
    img, d = new_canvas("Workload G: Multi-Core Throughput (M/s)", "3.66B/s @ 8T", GREEN_INK)
    legend_row(
        d,
        [
            ("MinimalStats", BLUE, "line"),
            ("Default telemetry", CYAN, "line"),
            ("malloc+free", ROSE, "line"),
        ],
    )
    threads = [1, 2, 4, 8]
    arx_min = [655.3, 1589.2, 3301.1, 3658.5]
    arx_def = [391.2, 662.3, 1279.4, 750.5]
    mlc = [23.5, 30.3, 86.5, 75.0]

    card(d, (22, 108, W - 22, 658))
    padL, padR, padT, padB = 112 * S, (W - 92) * S, 158 * S, 588 * S
    innerW, innerH = padR - padL, padB - padT
    maxY = 4200.0
    for t in range(0, 7):
        val = t * 700.0
        y = padB - (val / maxY) * innerH
        d.line([(padL, y), (padR, y)], fill=GRID, width=(2 if t == 0 else 1) * S)
        lbl = f"{int(val)}"
        d.text((padL - d.textlength(lbl, font=font(19, False, True)) - 12 * S, y - 11 * S), lbl, font=font(19, False, True), fill=INK3)

    def xy(i, val):
        return (padL + (i / (len(threads) - 1)) * innerW, padB - (val / maxY) * innerH)

    for i, th in enumerate(threads):
        x, _ = xy(i, 0)
        d.line([(x, padT), (x, padB)], fill=GRID, width=S)
        lbl = f"{th} Thread" if th == 1 else f"{th} Threads"
        d.text((x - d.textlength(lbl, font=font(21, True)) / 2, padB + 14 * S), lbl, font=font(21, True), fill=INK)

    for series, col_hex, alpha in [(arx_min, BLUE, 28), (arx_def, CYAN, 20), (mlc, ROSE, 18)]:
        pts = [xy(i, v) for i, v in enumerate(series)]
        curve = smooth_curve(pts, samples=24)
        ov = Image.new("RGBA", img.size, (0, 0, 0, 0))
        ImageDraw.Draw(ov).polygon([(curve[0][0], padB)] + curve + [(curve[-1][0], padB)], fill=hex_rgb(col_hex) + (alpha,))
        img.alpha_composite(ov)
        d = ImageDraw.Draw(img)
        for i in range(len(curve) - 1):
            d.line([curve[i], curve[i + 1]], fill=col_hex, width=5 * S)
        for i, (px, py) in enumerate(pts):
            d.ellipse([px - 9 * S, py - 9 * S, px + 9 * S, py + 9 * S], fill=col_hex, outline="#ffffff", width=3 * S)
            vt = f"{series[i]:,.1f}M"
            f = font(18, True)
            tw = d.textlength(vt, font=f)
            tx = px - tw / 2
            ty = py - 34 * S
            if i == 0:
                if series is arx_min:
                    tx, ty = px - 6 * S, py - 34 * S
                elif series is arx_def:
                    tx, ty = px + 22 * S, py - 2 * S
                else:
                    tx, ty = px + 22 * S, py - 24 * S
            elif series is arx_def and i == 3:
                tx, ty = px - tw + 10 * S, py + 16 * S
            elif i == 3:
                tx = px - tw + 10 * S
            d.text((tx, ty), vt, font=f, fill=col_hex)

    save_hi(img, "fig5_multicore_g.png")


def fig7_reset_cost():
    img, d = new_canvas("reset() Latency & Alignment Overhead", "19–54 ns", GREEN_INK)
    panels_y = (78, 658)

    # Left card: reset() bars
    card(d, (22, panels_y[0], 586, panels_y[1]))
    d.text((44 * S, 96 * S), "reset() Median Latency (ns)", font=font(22, True), fill=INK)
    resets = [
        ("A", "1 blk", 54.0, (BLUE_TOP, BLUE_BOT), BLUE),
        ("B", "1 blk", 19.1, (TEAL_TOP, TEAL_BOT), TEAL),
        ("C", "1 blk", 20.0, (TEAL_TOP, TEAL_BOT), TEAL),
        ("D", "1 blk", 19.1, (TEAL_TOP, TEAL_BOT), TEAL),
        ("E", "1 blk", 30.0, (CYAN_TOP, CYAN_BOT), CYAN),
        ("F", "10 blks", 47.0, (VIOLET_TOP, VIOLET_BOT), "#6d28d9"),
    ]
    padL, padR, padT, padB = 82 * S, 560 * S, 152 * S, 578 * S
    innerH = padB - padT
    maxY = 65.0
    for t in range(0, 6):
        val = t * 13.0
        y = padB - (val / maxY) * innerH
        d.line([(padL, y), (padR, y)], fill=GRID, width=(2 if t == 0 else 1) * S)
        lbl = f"{int(val)}"
        d.text((padL - d.textlength(lbl, font=font(17, False, True)) - 10 * S, y - 10 * S), lbl, font=font(17, False, True), fill=INK3)
    gw = (padR - padL) / len(resets)
    bw = 44 * S
    for i, (lbl, sub, val, grad, col) in enumerate(resets):
        gx = padL + i * gw + gw / 2
        h = (val / maxY) * innerH
        vgrad_bar(img, (gx - bw / 2, padB - h, gx + bw / 2, padB), grad[0], grad[1], radius=6)
        d = ImageDraw.Draw(img)
        vt = f"{val:.1f}"
        d.text((gx - d.textlength(vt, font=font(17, True)) / 2, padB - h - 25 * S), vt, font=font(17, True), fill=col)
        d.text((gx - d.textlength(lbl, font=font(20, True)) / 2, padB + 10 * S), lbl, font=font(20, True), fill=INK)
        d.text((gx - d.textlength(sub, font=font(14, False)) / 2, padB + 36 * S), sub, font=font(14, False), fill=INK3)

    # Right card: Utilization & Alignment Overhead
    card(d, (610, panels_y[0], W - 22, panels_y[1]))
    d.text((634 * S, 96 * S), "Utilization & Alignment Padding", font=font(22, True), fill=INK)
    util_rows = [
        ("WL-A  (1.5 MiB peak)", 50.0, 0.0),
        ("WL-B  (156.2 KiB peak)", 50.0, 0.0),
        ("WL-C  (2.5 MiB peak)", 83.3, 2.5),
        ("WL-D  (156.2 KiB peak)", 50.0, 0.0),
        ("WL-E  (390.8 KiB peak)", 50.0, 0.0),
        ("WL-F  (2.5 MiB • 9×)", 63.6, 2.5),
    ]
    rx, rw = 634 * S, 514 * S
    for i, (lbl, util, pad_pct) in enumerate(util_rows):
        ry = (158 + i * 74) * S
        d.text((rx, ry), lbl, font=font(17, True), fill=INK)
        rt = f"{util:.1f}% / {pad_pct:.1f}% pad"
        d.text((rx + rw - d.textlength(rt, font=font(15, True, True)), ry + 2 * S), rt, font=font(15, True, True), fill=INK3)
        by0, by1 = ry + 26 * S, ry + 52 * S
        d.rounded_rectangle([rx, by0, rx + rw, by1], radius=8 * S, fill="#e2e8f0")
        pay_pct = util * (1.0 - pad_pct / 100.0)
        pw1 = int(rw * pay_pct / 100.0)
        pw2 = max(0, int(rw * (util - pay_pct) / 100.0))
        hgrad_bar(img, (rx, by0, rx + pw1, by1), BLUE_TOP, (59, 130, 246), radius=8)
        if pw2 > 0:
            hgrad_bar(img, (rx + pw1 - 4 * S, by0, rx + pw1 + max(10 * S, pw2), by1), AMBER_TOP, AMBER_BOT, radius=4)
        d = ImageDraw.Draw(img)

    legend_row(d, [("Payload", BLUE, "box"), ("Pad (<5%)", AMBER, "box"), ("Free Tail", "#e2e8f0", "box")], x=634, y=614, gap=22)
    save_hi(img, "fig7_reset_cost.png")


def trim_editorial_diagrams():
    """Idempotently crop excess outer white margin from conceptual diagrams to align tightly in single rows."""
    pad = 14
    for name in ["fig0_graphical_abstract.png", "fig1_architecture.png", "fig6_usecases_map.png"]:
        p = OUT / name
        if not p.exists():
            continue
        im = Image.open(p).convert("RGB")
        arr = np.array(im)
        mask = (arr < 248).any(axis=2)
        if not mask.any():
            continue
        ys, xs = np.where(mask)
        x0, x1 = max(0, int(xs.min()) - pad), min(im.width, int(xs.max()) + pad + 1)
        y0, y1 = max(0, int(ys.min()) - pad), min(im.height, int(ys.max()) + pad + 1)
        # Only crop when meaningful extra white margin exists
        if x0 > 18 or y0 > 18 or (im.width - x1) > 18 or (im.height - y1) > 18:
            im.crop((x0, y0, x1, y1)).save(p, "PNG", optimize=True)


def copy_live_screenshots():
    mapping = {
        "studio-hero-light.png": "studio_overview_light.png",
        "dashboard-benchmarks-dark.png": "studio_benchmarks_dark.png",
        "dashboard-memory-dark.png": "studio_memory_dark.png",
        "dashboard-palette-dark.png": "studio_palette_dark.png",
    }
    for src_name, dst_name in mapping.items():
        src = REPO / "docs" / "images" / src_name
        if src.exists():
            shutil.copy2(src, OUT / dst_name)


if __name__ == "__main__":
    fig2_before_after()
    fig3_latency_af()
    fig4_speedup_heatmap()
    fig5_multicore_g()
    fig7_reset_cost()
    trim_editorial_diagrams()
    copy_live_screenshots()
    print(f"Generated IEEE-calibrated compact charts in {OUT}")
