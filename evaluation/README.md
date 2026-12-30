# PIXEL-2 单帧评测

这一步是「用数据说话」的落地：**固定仓库里的 PIXEL-2 规则包不动**，用人工标注过的主图，测出单帧判定指标。

> 当前状态（2026-12-30）：**不依赖硬件的部分已全部完成** —— 流程、脚本、配方、单测、
> 空台图自检和「OK / 划痕 / 磕碰 / 缺口」合成夹具全链路自检都已跑通；**真实样件图片待采集**。
> 仓库里只有空台图 `images/desk.png`（→ `REVIEW / empty`）和合成夹具（见 `fixtures/`），
> 两者都不能用来算真实准确率。

## 口径

- **单帧口径**：`iv_eval` 走的是 `Vision::observe` + `Engine::inspect`，不经过台架的连续 3 帧稳定、X1 时序和 `confirmRim`。报告里写明「单帧算法评估」。
- **真值 label**：`OK` | `scratch` | `dent` | `chip` | `through_notch`（除 `OK` 外都按缺陷 / NG 统计；通道表把 `through_notch` 归到 `chip`）。
- **关键指标**
  - OK 样本：自动放行率、**误报 NG 率**、转 REVIEW 率
  - NG 样本：自动检出率、**漏检（判 OK）率——必须为 0**、转 REVIEW 率
  - 分通道：`scratch` / `dent` / `chip` 的 NG 命中与 OK 误触发
  - 重复性：同一颗实物（`piece_id`）多次摆放的判定一致率
  - 裕度：各通道 `score − threshold`，为后续阈值调整留证据

## 目录

```text
evaluation/
├─ config/station.json       # prepare.py 从 bench/station.reference.json 生成的 PIXEL-2 配方
├─ images/                   # desk.png + 采集回来的主图（S0001.png ...，1280×720 PNG）
├─ models/                   # 从 bench/models 复制的 pixel / pixel-large 规则包
├─ manifest.json             # make_manifest.py 生成，传给 iv_eval
├─ ground_truth.csv          # 真值表（自己从模板复制后填写）
├─ ground_truth.template.csv
├─ make_manifest.py          # 校验真值表 + 图片，写出 manifest.json
├─ analyze.py                # 读 runs/<run>/*/record.json，输出 Markdown 报告
├─ run_eval.sh               # 一键：iv_eval -> analyze.py
├─ selftest/manifest.json    # 空台图自检用
├─ fixtures/                 # 合成夹具：生成脚本 + 4 张合成图 + 说明（非真实评测数据）
├─ reports/                  # analyze.py 输出的报告（fixture-smoke.md 等）
├─ tests/                    # 脚本单测（python3 -m unittest discover -s tests -v）
└─ runs/                     # 评测输出（已 gitignore）
```

`prepare.py`、`station.reference.json`、`desk.png`、`models/` 都是从 `bench/` 原样复制来的。`prepare.py` 会做 SHA-256 校验，拒绝覆盖已存在文件；`config/station.json` 和 `images/desk.png` 就是它生成的，不要再跑第二次。

## 0. 一次性构建（WSL）

```bash
cd ~/projects/IndustrialVision
cmake --preset host -DIV_ENABLE_PIXEL_BENCH=ON -DCMAKE_BUILD_TYPE=Release \
      -DIV_JSON_INCLUDE_DIR=$HOME/.local/include
cmake --build --preset host --target iv_eval --parallel 4
```

> 构建注意：Ubuntu 22.04 apt 的 nlohmann/json 是 3.10.5，编 `src/vision/vision.cpp:315` 时会在
> `std::optional<Json>` 转换上报 ambiguous。本项目已在 `~/.local/include/nlohmann/json.hpp`
> 放了 3.11.3（单头文件），所以配置时要带 `-DIV_JSON_INCLUDE_DIR=$HOME/.local/include`。
> 不改仓库里任何源码。

## 1. 采图（在 OK3576 台架上）

固定参考配方的机位、光照和木桌，**不要改阈值或规则包**：

1. 按台架正常流程放件，等画面稳定。
2. 点 **「保存试拍」**。原始 1280×720 PNG 会写到板端
   `~/IndustrialVision/pixel-1/data/bench/trials/`（`trial()` 保存的是相机原图 `f.bgr`）。
3. `scp` 拉回电脑，按 `S0001.png`、`S0002.png` … 重命名放进 `evaluation/images/`。
4. 每一次摆放都在 `ground_truth.csv` 里记一行。

采样目标（先跑通可用最小集 13 张：大小规格 OK 各 1 颗 × 5 个角度 + 现有缺口件 2–3 张）：

| 类别 | 小规格 | 大规格 |
| --- | --- | --- |
| OK 良品 | 5 颗 × 2 次摆放（0° / 60°） | 5 颗 × 2 次摆放 |
| `scratch` 端面划痕 | 2–3 张 | 2–3 张 |
| `dent` 端面磕碰 | 2–3 张 | 2–3 张 |
| `chip` 边缘缺料 | 2–3 张 | 2–3 张 |
| `through_notch` 贯通缺口 | — | 3 张 |

要求：

- 图片必须是 1280×720、8bit 3 通道 PNG（`make_manifest.py` 会检查尺寸）。
- 同一颗实物多次摆放：`piece_id` 用同一个（如 `P001`），`part_id` 每行唯一（`P001-r1`、`P001-r2`）；`iv_eval` 的 manifest 不允许 `part_id` 重复。
- 真值靠**人工目视**确认，别拿算法结果倒填；不要用规则包自带的拟合/验证主图充数。
- 缺陷样本不够多少就写多少，报告里如实写「该类暂无样本」。

## 2. 填真值表

```bash
cp ground_truth.template.csv ground_truth.csv
```

列说明：

| 列 | 含义 |
| --- | --- |
| `sample_id` | 图片编号，对应 `images/<sample_id>.png`，全表唯一 |
| `part_id` | 每次摆放的唯一编号（`P001-r1`…），全表唯一 |
| `piece_id` | 同一颗实物的编号（重复摆放共用，用于一致性统计） |
| `spec` | `small` 或 `large` |
| `label` | `OK` / `scratch` / `dent` / `chip` / `through_notch` |
| `note` | 备注（角度、位置、谁标的） |

## 3. 生成 manifest 并校验

```bash
cd ~/projects/IndustrialVision/evaluation
python3 make_manifest.py
```

它会检查：`sample_id`/`part_id` 非空且唯一、`piece_id`/`label` 非空、每个 PNG 存在且尺寸为 1280×720，然后在同目录写出 `manifest.json`（只有 `part_id`、`sample_id`、`image` 三个字段，符合 `readJobs` 的硬要求）。

## 4. 跑评测并出报告

```bash
./run_eval.sh runs/20261230-01
```

等价于两步：

```bash
../build/host/iv_eval --config config/station.json --input manifest.json --out runs/20261230-01
python3 analyze.py runs/20261230-01 ground_truth.csv --out reports/20261230-01.md
```

`--out` 必须是新目录（`iv_eval` 拒绝覆盖）。输出：

- `runs/<run>/results.csv`、`predictions.json`、`run.json`（看 `complete: true`）
- `runs/<run>/<序号>/record.json`：`decision`、`reason`、`evidence.rules.triggered`、各通道 `score`/`threshold`、`quality.reason` 等
- `reports/<run>.md`：判定矩阵、误报/漏检/REVIEW、通道命中、异常样本清单、重复一致率、裕度表

## 5. 读数注意

- **阈值现状**：两套 `rules.json` 的 `threshold.scratch` 和 `threshold.dent` 都是 `0`（检出任一候选区域就 NG）；`chip` 才有非零阈值（小 80.57 / 大 725.43）。所以 `scratch`/`dent` 的裕度表只能看分数分布，`chip` 可以做阈值倍率扫描。
- `REVIEW` 不等于漏检，也不等于放行：它单独计入「转人工率」。**NG→OK 的漏检必须为 0**。
- 多帧复核（`confirmRim`、连续 3 帧、X1 时序）不在本表的单帧口径里；那部分用台架实跑或 `iv_station --replay` 验证。

## 6. 已做的自检（不需要硬件）

1. **空台图**：`runs/selftest-desk` —— `images/desk.png` → `decision: REVIEW`，`reason: empty`，
   `run.json complete: true`，`package: 1f1d3651…`。
2. **合成夹具全链路**：`fixtures/` 用规则包的 `template.png` + `desk.png` 拼出 4 张 1280×720 主图
   （OK / scratch / dent / chip，**不是实物照片**），经真实 `iv_eval` 跑出：

   | sample_id | 真值 | 判定 | 原因 | triggered |
   | --- | --- | --- | --- | --- |
   | SYN-OK | OK | OK | 已启用的检查项均未超限 | — |
   | SYN-SCRATCH | scratch | NG | 疑似划痕 | `scratch` 2628.18 / 0 |
   | SYN-DENT | dent | NG | 疑似磕碰 | `dent` 19567.0 / 0 |
   | SYN-CHIP | chip | NG | 疑似磕碰、疑似缺口 | `dent` 3132.0 / 0、`chip` 338.11 / 80.57 |

   完整报告：[reports/fixture-smoke.md](reports/fixture-smoke.md)，说明：[fixtures/README.md](fixtures/README.md)。
   它只证明「配置 → 定位 → 对齐 → 三通道评分 → 落盘 → 汇总表」整条链路和 `analyze.py` 是对的，
   **不能当准确性结论**。
3. **脚本单测**：`python3 -m unittest discover -s tests -v`（4 个用例：manifest 字段/唯一性/缺图/尺寸校验，
   以及 analyze.py 的判定矩阵、通道命中、一致率输出）。

## 7. 下一步（拿到真图后）

- [ ] 采 1280×720 原图 → `evaluation/images/`
- [ ] 填 `evaluation/ground_truth.csv`
- [ ] `python3 make_manifest.py && ./run_eval.sh runs/<日期>-01`
- [ ] 把 `reports/<日期>-01.md` 的判定矩阵和指标抄进主 `README.md` 的 Evaluation 小节，附 CSV
