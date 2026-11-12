"""Analyse the frame series written by renderer-ao-temporal-test.sh.

    py renderer-ao-temporal-analyze.py <output-root> [report-dir]

Frames are the AO-only debug view (grey = AO, HUD keeps its colour). Analysis
is limited to the world area above the cockpit, minus coloured HUD pixels.
All numbers are in 8-bit display levels on those pixels.

Fixed-camera cases (static, phase):
    per-pixel temporal standard deviation and peak-to-peak range over the run.
    Nothing in the scene moves, so all of it is noise or shimmer.

Moving cases (slow, medium):
    flicker  = |a[t-1] - 2 a[t] + a[t+1]| / 2, the part of the change that is
               not a steady drift. Steady motion over a smooth AO field gives a
               small value; frame-to-frame flicker gives a large one.
    ratio    = mean flicker / mean |a[t] - a[t-1]|. Scale-free: it does not
               reward a filter merely for being blurrier. About 0.87 for pure
               white noise, near 0 for smooth motion.

Also writes, per case, an animated side-by-side crop (contrast x4) and an x-t
slice (one scanline over time) so shimmer can be judged by eye.
"""
import glob
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

METHODS = [("sep", "separable 13+13"), ("dual", "dual x2"), ("hex", "hex 540p")]
CASES = ["static", "phase", "slow", "medium"]


def load(root, tag):
    files = sorted(glob.glob(os.path.join(root, tag, "*frame*.png")))
    if len(files) < 8:
        return None, None
    grey = []
    colour = None
    for name in files:
        rgb = np.asarray(Image.open(name).convert("RGB"))
        spread = rgb.max(axis=2).astype(np.int16) - rgb.min(axis=2)
        colour = spread > 3 if colour is None else colour | (spread > 3)
        grey.append(rgb[:, :, 1].copy())
    stack = np.stack(grey).astype(np.float32)
    # Grow the coloured (HUD/cockpit) region so its soft edges are excluded too.
    mask = ~colour
    for _ in range(4):
        m = mask.copy()
        m[1:, :] &= mask[:-1, :]; m[:-1, :] &= mask[1:, :]
        m[:, 1:] &= mask[:, :-1]; m[:, :-1] &= mask[:, 1:]
        mask = m
    # The cockpit is grey too, and its displays animate. Keep to the world area
    # above it and inside the HUD margins; colour alone cannot tell them apart.
    height, width = mask.shape
    region = np.zeros_like(mask)
    region[int(height * 0.10):int(height * 0.52), int(width * 0.12):int(width * 0.88)] = True
    mask &= region
    return stack, mask


def percentiles(values):
    return np.percentile(values, [99.0, 99.9]) if values.size else (0.0, 0.0)


def fixed_metrics(stack, mask):
    std = stack.std(axis=0)[mask]
    span = (stack.max(axis=0) - stack.min(axis=0))[mask]
    p99, p999 = percentiles(std)
    return {"mean_std": float(std.mean()), "p99_std": float(p99), "p99.9_std": float(p999),
            "max_range": float(span.max()), "pct_range>=3": float(100.0 * (span >= 3).mean())}


def moving_metrics(stack, mask):
    first = np.abs(stack[1:] - stack[:-1])[:, mask]
    second = (np.abs(stack[:-2] - 2 * stack[1:-1] + stack[2:]) / 2)[:, mask]
    p99, p999 = percentiles(second)
    return {"mean_flicker": float(second.mean()), "p99_flicker": float(p99), "p99.9_flicker": float(p999),
            "pct_flicker>=2": float(100.0 * (second >= 2).mean()),
            "ratio": float(second.mean() / max(first.mean(), 1e-9))}


def stretch(a):
    return np.clip((a - 190.0) / 65.0, 0, 1) * 255.0


def busiest_window(stack, mask, width, height):
    """A HUD-free window with the most AO structure, so the visuals show something."""
    mean = stack.mean(axis=0)
    best = None
    step = max(40, width // 4)
    for y in range(0, mean.shape[0] - height, step):
        for x in range(0, mean.shape[1] - width, step):
            if not mask[y:y + height, x:x + width].all():
                continue
            score = mean[y:y + height, x:x + width].std()
            if best is None or score > best[0]:
                best = (score, x, y)
    return (best[1], best[2]) if best else (0, 0)


def visuals(report, case, temporal, runs):
    present = [(label, stack) for (_, label), (stack, _) in zip(METHODS, runs) if stack is not None]
    if not present:
        return
    reference_stack, reference_mask = next((s, m) for s, m in runs if s is not None)
    width, height = 360, 270
    x, y = busiest_window(reference_stack, reference_mask, width, height)
    frames = []
    count = min(stack.shape[0] for _, stack in present)
    for t in range(count):
        canvas = Image.new("L", (len(present) * (width + 4) + 4, height + 22), 24)
        draw = ImageDraw.Draw(canvas)
        for i, (label, stack) in enumerate(present):
            crop = stretch(stack[t, y:y + height, x:x + width]).astype(np.uint8)
            canvas.paste(Image.fromarray(crop), (4 + i * (width + 4), 18))
            draw.text((8 + i * (width + 4), 3), label, fill=255)
        frames.append(canvas)
    frames[0].save(os.path.join(report, f"{case}-{temporal}.gif"), save_all=True,
                   append_images=frames[1:], duration=66, loop=0)
    # x-t slice: one scanline through the window over time, each frame 6 rows tall.
    row = y + height // 2
    slices = Image.new("L", (len(present) * (width + 4) + 4, count * 6 + 22), 24)
    draw = ImageDraw.Draw(slices)
    for i, (label, stack) in enumerate(present):
        line = stretch(stack[:count, row, x:x + width]).astype(np.uint8)
        slices.paste(Image.fromarray(np.repeat(line, 6, axis=0)), (4 + i * (width + 4), 18))
        draw.text((8 + i * (width + 4), 3), label, fill=255)
    slices.save(os.path.join(report, f"{case}-{temporal}-xt.png"))


def main():
    root = sys.argv[1]
    report = sys.argv[2] if len(sys.argv) > 2 else os.path.join(root, "report")
    os.makedirs(report, exist_ok=True)
    lines = []
    for temporal in ["t1", "t0"]:
        lines.append(f"== temporal accumulation {'as configured' if temporal == 't1' else 'disabled'}")
        for case in CASES:
            runs = [load(root, f"{key}-{case}-{temporal}") for key, _ in METHODS]
            if all(stack is None for stack, _ in runs):
                continue
            lines.append(f"-- {case}")
            for (key, label), (stack, mask) in zip(METHODS, runs):
                if stack is None:
                    continue
                metrics = fixed_metrics(stack, mask) if case in ("static", "phase") else moving_metrics(stack, mask)
                lines.append(f"   {label:16s} " + "  ".join(f"{k}={v:.4f}" for k, v in metrics.items()) +
                             f"  (frames={stack.shape[0]}, ao_pixels={100.0 * mask.mean():.0f}%)")
            visuals(report, case, temporal, runs)
    text = "\n".join(lines)
    print(text)
    with open(os.path.join(report, "metrics.txt"), "w") as handle:
        handle.write(text + "\n")


if __name__ == "__main__":
    main()
