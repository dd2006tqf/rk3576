#!/usr/bin/env python3
"""生成合成夹具图（不属于真实评测数据！）。

用途：在没有实物样件的情况下，用规则包里的对齐模板 + 空台图拼出
OK / scratch / dent / chip 四种 1280x720 主图，验证 iv_eval -> analyze.py
整条流水线能跑通并产出各通道的命中结果。

注意：这些图是用规则包自己的 template.png 拼出来的，**不能**用于
估计真实误报率/漏检率，只能作为流程自检夹具。
"""
from pathlib import Path
from PIL import Image, ImageDraw
import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]  # 项目根目录
OUT = HERE / "synthetic"
IMG = OUT / "images"

DESK = ROOT / "bench" / "desk.png"
TMPL = ROOT / "bench" / "models" / "pixel" / "template.png"

SIDE = int(round(512 * 75.7571801935597 / 340))  # 小规格：512 对齐画布缩回 1280x720 的尺寸
CX, CY = 438, 468  # 小规格 ROI 中心


def build(mode: str) -> Image.Image:
    desk = np.array(Image.open(DESK).convert("RGB")).astype(np.float32)
    tmpl0 = np.array(Image.open(TMPL)).astype(np.float32)

    tmpl_img = Image.fromarray(tmpl0.astype(np.uint8)).convert("L")
    draw = ImageDraw.Draw(tmpl_img)
    if mode == "scratch":
        # 端面右侧一条弦向细划痕（不接触内孔和外沿，避免变成贯通缺口）
        pts = [
            (256 + 140 * np.cos(np.deg2rad(a)), 256 + 140 * np.sin(np.deg2rad(a)))
            for a in (-18, -9, 0, 9, 18)
        ]
        draw.line(pts, fill=0, width=5)
    elif mode == "dent":
        cx, cy = 256 + 125 * np.cos(np.deg2rad(60)), 256 + 125 * np.sin(np.deg2rad(60))
        draw.ellipse([cx - 8, cy - 6, cx + 8, cy + 6], fill=45)
    tmpl = np.array(tmpl_img).astype(np.float32)

    timg = Image.fromarray(tmpl.astype(np.uint8), "L").resize((SIDE, SIDE), Image.LANCZOS)
    tsmall = np.array(timg).astype(np.float32)

    yy, xx = np.mgrid[0:512, 0:512]
    r = np.hypot(xx - 256, yy - 256)
    alpha_full = np.clip((tmpl0 - 155.0) / 60.0, 0.0, 1.0)
    alpha_full[r > 215] = 0
    if mode == "chip":
        ang = (np.degrees(np.arctan2(yy - 256, xx - 256)) + 360) % 360
        ang = np.where(ang > 180, ang - 360, ang)
        cut = (r > 160) & (r < 220) & (ang > 8) & (ang < 22)
        alpha_full[cut] = 0
    alpha = np.array(
        Image.fromarray((alpha_full * 255).astype(np.uint8), "L").resize((SIDE, SIDE), Image.LANCZOS)
    ).astype(np.float32) / 255.0

    # 给端面加一圈机加工纹理（让清晰度 laplacian_variance >= 15）
    cyy, cxx = np.mgrid[0:SIDE, 0:SIDE].astype(np.float32)
    rr = np.hypot(cxx - (SIDE - 1) / 2.0, cyy - (SIDE - 1) / 2.0)
    tex = np.clip(tsmall + 8.0 * np.sin(2 * np.pi * rr / 7.0), 0, 247)

    x0, y0 = CX - SIDE // 2, CY - SIDE // 2
    out = desk.copy()
    patch = out[y0:y0 + SIDE, x0:x0 + SIDE].copy()
    for c in range(3):
        patch[..., c] = patch[..., c] * (1 - alpha) + tex * alpha
    out[y0:y0 + SIDE, x0:x0 + SIDE] = patch
    return Image.fromarray(np.clip(out, 0, 255).astype(np.uint8))


def main():
    IMG.mkdir(parents=True, exist_ok=True)
    items = [
        ("SYN-OK", "ok", "OK", "合成夹具：模板重建良品"),
        ("SYN-SCRATCH", "scratch", "scratch", "合成夹具：端面划痕线"),
        ("SYN-DENT", "dent", "dent", "合成夹具：端面凹坑"),
        ("SYN-CHIP", "chip", "chip", "合成夹具：外沿缺口"),
    ]
    manifest = []
    gt = ["sample_id,part_id,piece_id,spec,label,note"]
    for sid, mode, label, note in items:
        build(mode).save(IMG / f"{sid}.png")
        manifest.append({"part_id": f"FIX-{sid}", "sample_id": sid, "image": f"images/{sid}.png"})
        gt.append(f"{sid},FIX-{sid},FIX-{sid},small,{label},{note}")

    import json
    (OUT / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (OUT / "ground_truth.csv").write_text("\n".join(gt) + "\n", encoding="utf-8")
    print(f"wrote {OUT}/manifest.json and {len(items)} images")


if __name__ == "__main__":
    main()
