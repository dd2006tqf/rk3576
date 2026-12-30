#!/usr/bin/env python3
"""把 ground_truth.csv 转成 iv_eval 需要的 manifest.json，并做基本校验。

用法:
    python3 make_manifest.py                 # 默认读同目录 ground_truth.csv
    python3 make_manifest.py --out manifest.json

ground_truth.csv 列:
    sample_id, part_id, piece_id, spec, label, note

硬性要求（iv_eval 的 readJobs 会拒绝不满足的清单）:
    * manifest 每行只能有 part_id / sample_id / image 三个字段
    * part_id 在整份清单里唯一，sample_id 也唯一
    * image 路径相对于 manifest.json 所在目录

图片约定: images/<sample_id>.png，且为 1280x720 的 PNG。
"""
import argparse
import csv
import json
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def png_size(path):
    """只读 PNG 头，不依赖第三方库。"""
    with open(path, "rb") as f:
        if f.read(8) != b"\x89PNG\r\n\x1a\n":
            return None
        f.read(4)  # chunk length
        if f.read(4) != b"IHDR":
            return None
        w, h = struct.unpack(">II", f.read(8))
        return w, h


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("gt", nargs="?", default=str(ROOT / "ground_truth.csv"))
    ap.add_argument("--out", default=str(ROOT / "manifest.json"))
    ap.add_argument("--width", type=int, default=1280)
    ap.add_argument("--height", type=int, default=720)
    args = ap.parse_args()

    gt_path = Path(args.gt)
    if not gt_path.exists():
        sys.exit(f"找不到真值表: {gt_path}\n先 cp ground_truth.template.csv ground_truth.csv 再填写。")

    with open(gt_path, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    rows = [{k: (v or "").strip() for k, v in row.items() if k is not None} for row in rows]

    errors = []
    samples = set()
    parts = set()
    manifest = []
    for i, row in enumerate(rows, start=2):
        sid = row.get("sample_id", "")
        pid = row.get("part_id", "")
        if not sid:
            errors.append(f"第 {i} 行: sample_id 为空")
            continue
        if not pid:
            errors.append(f"第 {i} 行({sid}): part_id 为空")
            continue
        if sid in samples:
            errors.append(f"第 {i} 行: sample_id 重复: {sid}")
        if pid in parts:
            errors.append(f"第 {i} 行: part_id 重复: {pid}（同一颗实物多次摆放请写成 P001-r1 / P001-r2）")
        samples.add(sid)
        parts.add(pid)
        label = row.get("label", "")
        if not label:
            errors.append(f"第 {i} 行({sid}): label 为空")
        piece = row.get("piece_id", "")
        if not piece:
            errors.append(f"第 {i} 行({sid}): piece_id 为空")

        img = ROOT / "images" / f"{sid}.png"
        if not img.exists():
            errors.append(f"缺图片: {img}")
            continue
        size = png_size(img)
        if size != (args.width, args.height):
            errors.append(f"{img.name}: 尺寸 {size} 不是 {args.width}x{args.height} 的 PNG")
            continue
        manifest.append({"part_id": pid, "sample_id": sid, "image": f"images/{sid}.png"})

    if errors:
        print(f"发现 {len(errors)} 个问题:", file=sys.stderr)
        for e in errors:
            print("  -", e, file=sys.stderr)
        sys.exit(1)

    out = Path(args.out)
    out.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    labels = Counter(r["label"] for r in rows)
    pieces = defaultdict(list)
    for r in rows:
        pieces[r["piece_id"]].append(r["label"])
    print(f"写入 {out}（{len(manifest)} 条）")
    print("label 分布:", ", ".join(f"{k}={v}" for k, v in labels.items()))
    print(f"实物数: {len(pieces)}，其中重复摆放的: "
          f"{sum(1 for v in pieces.values() if len(v) > 1)}")


if __name__ == "__main__":
    main()
