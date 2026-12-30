# 合成夹具自检（非真实评测数据）

**这些图片不是实物拍摄，不能用来估计真实误报率/漏检率。** 它们只是用规则包自带的
`template.png` + `bench/desk.png` 拼出来的 1280×720 合成主图，用来在没有硬件时验证
`iv_eval → analyze.py` 整条流水线能走通、各规则通道都能出分。

## 生成方式

脚本：[make_synthetic.py](make_synthetic.py)（依赖 `python3-numpy`、`python3-pil`，`sudo apt-get install python3-numpy python3-pil`）

- 把 `bench/models/pixel/template.png`（512×512 对齐图）按 `340 / 75.757 ≈ 4.488` 缩回 114×114，
  贴到 `bench/desk.png` 的小规格 ROI 中心 `(438, 468)`，仅保留亮端面（模板自身抠出的 alpha）。
- 端面加一圈正弦机加工纹理（周期 7 px、幅度 8 灰阶），让 `laplacian_variance` 过清晰度门限（15）。
- 三个缺陷图分别改模板：
  - `scratch`：端面右侧弦向细线（宽 5 px，不接触内孔/外沿——否则会被当成贯通缺口/开口轮廓）
  - `dent`：端面右侧 16×12 px 深色椭圆
  - `chip`：外沿 8°–22° 扇区挖掉一段（r 160–220 px）

输出在 `synthetic/`：`images/SYN-{OK,SCRATCH,DENT,CHIP}.png`、`manifest.json`、`ground_truth.csv`。

## 复现

```bash
cd ~/projects/IndustrialVision/evaluation
python3 fixtures/make_synthetic.py
rm -rf runs/fixture-smoke
../build/host/iv_eval --config config/station.json \
  --input fixtures/synthetic/manifest.json --out runs/fixture-smoke
python3 analyze.py runs/fixture-smoke fixtures/synthetic/ground_truth.csv \
  --out reports/fixture-smoke.md --title "PIXEL-2 合成夹具自检（非真实评测数据）"
```

> 每次 iv_eval 都要用新的输出目录；`runs/` 已在 `.gitignore` 里，`reports/fixture-smoke.md` 入库。

## 结果（PIXEL-2，package `1f1d3651…`）

| sample_id | 真值 | 判定 | 原因 | triggered（score / threshold） |
| --- | --- | --- | --- | --- |
| SYN-OK | OK | OK | 已启用的检查项均未超限 | — |
| SYN-SCRATCH | scratch | NG | 疑似划痕 | `scratch` 2628.18 / 0 |
| SYN-DENT | dent | NG | 疑似磕碰 | `dent` 19567.0 / 0 |
| SYN-CHIP | chip | NG | 疑似磕碰、疑似缺口 | `dent` 3132.0 / 0、`chip` 338.11 / 80.57 |

完整报告：[../reports/fixture-smoke.md](../reports/fixture-smoke.md)

说明：`SYN-CHIP` 同时触发了 `dent` 和 `chip` 两个通道（缺口边缘的暗区也被 dent 通道算分），
这在真实缺口件上也可能出现；评估时按真值 `chip` 记通道命中即可。

## 这组夹具证明了什么 / 没证明什么

- 证明了：配置/规则包加载、曝光/前景/定位/质量/对齐/规则/字段落盘/分析脚本全链路可运行；
  三个缺陷通道各自能被打出 > 阈值的分数；`analyze.py` 的判定矩阵、通道命中、裕度表输出正确。
- 没证明：任何实测精度、误报率、漏检率、阈值是否合理。真实评测请按 [../README.md](../README.md) 采图。
