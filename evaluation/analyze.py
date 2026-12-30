#!/usr/bin/env python3
"""汇总 iv_eval 单帧评估输出，生成 Markdown 报告。

用法:
    python3 analyze.py runs/20261230-01 ground_truth.csv [--out reports/20261230-01.md]

真值标签 label 约定: OK | scratch | dent | chip | through_notch
（除 OK 外的标签都按缺陷 / NG 统计；通道列把 through_notch 归到 chip。）
"""
import argparse
import csv
import json
from collections import Counter, defaultdict
from pathlib import Path

CHANNELS = ("scratch", "dent", "chip")
DECISIONS = ("OK", "NG", "REVIEW", "ERROR")


def pct(a, b):
    return f"{a}/{b} ({100.0 * a / b:.1f}%)" if b else "-"


def load_gt(path):
    with open(path, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    gt = {}
    for row in rows:
        row = {k: (v or "").strip() for k, v in row.items() if k is not None}
        sid = row.get("sample_id", "")
        if sid:
            gt[sid] = row
    return gt


def load_records(run_dir):
    recs = []
    for p in Path(run_dir).glob("*/record.json"):
        if not p.parent.name.isdigit():
            continue
        recs.append(json.loads(p.read_text(encoding="utf-8")))
    recs.sort(key=lambda r: (int(r.get("directory", 0) or 0), r.get("sample_id", "")))
    return recs


def rules_of(r):
    ev = r.get("evidence") or {}
    return ev.get("rules") or {}


def triggered(r):
    t = rules_of(r).get("triggered")
    return list(t) if isinstance(t, list) else []


def is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("run_dir")
    ap.add_argument("gt", nargs="?", default="ground_truth.csv")
    ap.add_argument("--out", default=None, help="把 Markdown 报告写到这个路径")
    ap.add_argument("--title", default="PIXEL-2 单帧评测报告", help="报告标题")
    args = ap.parse_args()

    gt = load_gt(args.gt)
    records = load_records(args.run_dir)
    run_json = Path(args.run_dir) / "run.json"
    run_meta = json.loads(run_json.read_text(encoding="utf-8")) if run_json.exists() else {}

    out = []
    add = out.append

    add(f"# {args.title}")
    add("")
    add(f"- run 目录: `{args.run_dir}`")
    if run_meta:
        add(f"- run_id: `{run_meta.get('run_id', '?')}`，complete: `{run_meta.get('complete', '?')}`")
        add(f"- package: `{run_meta.get('package', '?')}`")
    add(f"- 真值条数: {len(gt)}，评估记录条数: {len(records)}")
    add("")

    recs = []
    no_gt = []
    for r in records:
        g = gt.get(r.get("sample_id", ""))
        if g is None:
            no_gt.append(r.get("sample_id", "?"))
            continue
        recs.append((r, g))
    seen = {r.get("sample_id") for r, _ in recs}
    missing = sorted(set(gt) - seen)
    if no_gt:
        add(f"> ⚠ 没有真值的样本记录: {', '.join(no_gt)}")
    if missing:
        add(f"> ⚠ 真值里有、结果里没有的样本: {', '.join(missing)}")
    if not recs:
        add("")
        add("没有可统计的样本。")
        text = "\n".join(out) + "\n"
        print(text)
        if args.out:
            Path(args.out).parent.mkdir(parents=True, exist_ok=True)
            Path(args.out).write_text(text, encoding="utf-8")
        return
    add("")

    labels = sorted({g.get("label", "") for _, g in recs})

    # 1. 样本构成
    add("## 1. 样本构成")
    add("")
    specs = sorted({g.get("spec", "") for _, g in recs})
    if any(specs):
        add("| label \\ spec | " + " | ".join(s or "-" for s in specs) + " | 合计 |")
        add("| --- |" + " --- |" * (len(specs) + 1))
        for t in labels:
            counts = Counter(g.get("spec", "") for _, g in recs if g.get("label") == t)
            add(f"| {t} | " + " | ".join(str(counts.get(s, 0)) for s in specs) + f" | {sum(counts.values())} |")
        add("")
    else:
        add(", ".join(f"{t}: {sum(1 for _, g in recs if g.get('label') == t)}" for t in labels))
        add("")

    # 2. 判定矩阵
    add("## 2. 判定矩阵（真值 × 自动判定）")
    add("")
    add("| 真值\\判定 | " + " | ".join(DECISIONS) + " | 合计 |")
    add("| --- |" + " --- |" * (len(DECISIONS) + 1))
    for t in labels:
        c = Counter(r.get("decision", "?") for r, g in recs if g.get("label") == t)
        add(f"| {t} | " + " | ".join(str(c.get(d, 0)) for d in DECISIONS) + f" | {sum(c.values())} |")
    add("")

    ok = [(r, g) for r, g in recs if g.get("label") == "OK"]
    ng = [(r, g) for r, g in recs if g.get("label") != "OK"]

    # 3. 安全口径
    add("## 3. 安全口径")
    add("")
    if ok:
        add(f"- OK 样本 {len(ok)} 张：自动放行 **{pct(sum(r.get('decision') == 'OK' for r, _ in ok), len(ok))}**，"
            f"误报 NG {pct(sum(r.get('decision') == 'NG' for r, _ in ok), len(ok))}，"
            f"转 REVIEW {pct(sum(r.get('decision') == 'REVIEW' for r, _ in ok), len(ok))}，"
            f"ERROR {pct(sum(r.get('decision') == 'ERROR' for r, _ in ok), len(ok))}")
    else:
        add("- 没有 OK 样本")
    if ng:
        add(f"- NG 样本 {len(ng)} 张：自动检出 **{pct(sum(r.get('decision') == 'NG' for r, _ in ng), len(ng))}**，"
            f"**漏检（判 OK）{pct(sum(r.get('decision') == 'OK' for r, _ in ng), len(ng))}**，"
            f"转 REVIEW {pct(sum(r.get('decision') == 'REVIEW' for r, _ in ng), len(ng))}，"
            f"ERROR {pct(sum(r.get('decision') == 'ERROR' for r, _ in ng), len(ng))}")
    else:
        add("- 没有 NG 样本")
    add("")

    # 4. 通道
    add("## 4. 通道命中 / 误触发")
    add("")
    add("| 通道 | NG 命中 | OK 误触发 |")
    add("| --- | --- | --- |")
    for ch in CHANNELS:
        targets = [r for r, g in ng
                   if ch in g.get("label", "") or (ch == "chip" and "through" in g.get("label", ""))]
        hit = sum(ch in triggered(r) for r in targets)
        fp = sum(ch in triggered(r) for r, _ in ok)
        add(f"| {ch} | {pct(hit, len(targets))} | {pct(fp, len(ok))} |")
    add("")
    add("> 贯通缺口记录在 `chip` 通道（`evidence.rules.chip.method == \"through_notch\"`）。")
    add("")

    # 5. 异常清单
    add("## 5. 需要看的样本")
    add("")
    anomalous = []
    for r, g in recs:
        label = g.get("label", "")
        d = r.get("decision", "?")
        if label == "OK" and d != "OK":
            anomalous.append((r, g))
        elif label != "OK" and d != "NG":
            anomalous.append((r, g))
    if anomalous:
        add("| sample_id | 真值 | 判定 | 原因 |")
        add("| --- | --- | --- | --- |")
        for r, g in anomalous:
            reason = str(r.get("reason", "")).replace("|", "\\|")
            add(f"| {r.get('sample_id')} | {g.get('label')} | {r.get('decision')} | {reason} |")
    else:
        add("全部样本都按真值给出了 OK / NG。")
    add("")

    # 6. REVIEW/ERROR 原因
    reasons = Counter(str(r.get("reason", "")) for r, _ in recs
                      if r.get("decision") in ("REVIEW", "ERROR"))
    if reasons:
        add("## 6. REVIEW / ERROR 原因 Top")
        add("")
        for reason, n in reasons.most_common(10):
            add(f"- {n:3d} × {reason}")
        add("")

    # 7. 重复性
    add("## 7. 同一实物多次摆放一致率")
    add("")
    pieces = defaultdict(list)
    for r, g in recs:
        key = g.get("piece_id") or g.get("part_id") or r.get("part_id", "")
        pieces[key].append(r.get("decision", "?"))
    repeated = {k: v for k, v in pieces.items() if len(v) > 1}
    if repeated:
        full = 0
        for piece, ds in sorted(repeated.items()):
            top = Counter(ds).most_common(1)[0][1]
            full += (top == len(ds))
            add(f"- {piece}: {'/'.join(ds)} → 一致 {top}/{len(ds)}")
        add("")
        add(f"有重复摆放的实物 {len(repeated)} 颗，全部一致的 {full}/{len(repeated)}。")
    else:
        add("没有同一实物的多次摆放记录。")
    add("")

    # 8. 通道裕度
    add("## 8. 通道裕度（score − threshold）")
    add("")
    add("| 通道 | label | n | 最小 margin | 最大 margin |")
    add("| --- | --- | --- | --- | --- |")
    for ch in CHANNELS:
        for t in labels:
            vals = []
            for r, g in recs:
                if g.get("label") != t:
                    continue
                c = rules_of(r).get(ch) or {}
                if is_num(c.get("score")) and is_num(c.get("threshold")):
                    vals.append(c["score"] - c["threshold"])
            if vals:
                add(f"| {ch} | {t} | {len(vals)} | {min(vals):.2f} | {max(vals):.2f} |")
    add("")
    add("> 注意：当前两套规则包的 `threshold.scratch` 和 `threshold.dent` 都是 0，"
        "只要检出候选区域就判 NG；`chip` 才有非零阈值，可以做阈值倍率扫描。")
    add("")

    text = "\n".join(out) + "\n"
    print(text)
    if args.out:
        Path(args.out).parent.mkdir(parents=True, exist_ok=True)
        Path(args.out).write_text(text, encoding="utf-8")


if __name__ == "__main__":
    main()
