#!/usr/bin/env bash
# 一键：校验真值表 -> 生成 manifest -> 跑 iv_eval -> 出 Markdown 报告
# 用法: ./run_eval.sh [runs/名字]
set -euo pipefail
cd "$(dirname "$0")"

bin=../build/host/iv_eval
[[ -x "$bin" ]] || { echo "找不到 $bin，请先按 README 编译 iv_eval" >&2; exit 1; }
[[ -f manifest.json ]] || { echo "先运行: python3 make_manifest.py" >&2; exit 1; }

run=${1:-runs/$(date +%Y%m%d-%H%M%S)}
if [[ -e "$run" ]]; then
    echo "输出目录已存在: $run（iv_eval 要求新目录）" >&2
    exit 1
fi

"$bin" --config config/station.json --input manifest.json --out "$run"
mkdir -p reports
python3 analyze.py "$run" ground_truth.csv --out "reports/$(basename "$run").md"
