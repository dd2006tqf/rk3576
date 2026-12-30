# PIXEL-2 合成夹具自检（非真实评测数据）

- run 目录: `runs/fixture-smoke`
- run_id: `20e8c4a2c85a4479be12d5aa2c37fd21`，complete: `True`
- package: `1f1d3651d463f9f9604256f0d2f1bd0e5a96f914bcf90830b4c955231953e977`
- 真值条数: 4，评估记录条数: 4


## 1. 样本构成

| label \ spec | small | 合计 |
| --- | --- | --- |
| OK | 1 | 1 |
| chip | 1 | 1 |
| dent | 1 | 1 |
| scratch | 1 | 1 |

## 2. 判定矩阵（真值 × 自动判定）

| 真值\判定 | OK | NG | REVIEW | ERROR | 合计 |
| --- | --- | --- | --- | --- | --- |
| OK | 1 | 0 | 0 | 0 | 1 |
| chip | 0 | 1 | 0 | 0 | 1 |
| dent | 0 | 1 | 0 | 0 | 1 |
| scratch | 0 | 1 | 0 | 0 | 1 |

## 3. 安全口径

- OK 样本 1 张：自动放行 **1/1 (100.0%)**，误报 NG 0/1 (0.0%)，转 REVIEW 0/1 (0.0%)，ERROR 0/1 (0.0%)
- NG 样本 3 张：自动检出 **3/3 (100.0%)**，**漏检（判 OK）0/3 (0.0%)**，转 REVIEW 0/3 (0.0%)，ERROR 0/3 (0.0%)

## 4. 通道命中 / 误触发

| 通道 | NG 命中 | OK 误触发 |
| --- | --- | --- |
| scratch | 1/1 (100.0%) | 0/1 (0.0%) |
| dent | 1/1 (100.0%) | 0/1 (0.0%) |
| chip | 1/1 (100.0%) | 0/1 (0.0%) |

> 贯通缺口记录在 `chip` 通道（`evidence.rules.chip.method == "through_notch"`）。

## 5. 需要看的样本

全部样本都按真值给出了 OK / NG。

## 7. 同一实物多次摆放一致率

没有同一实物的多次摆放记录。

## 8. 通道裕度（score − threshold）

| 通道 | label | n | 最小 margin | 最大 margin |
| --- | --- | --- | --- | --- |
| scratch | OK | 1 | 0.00 | 0.00 |
| scratch | chip | 1 | 0.00 | 0.00 |
| scratch | dent | 1 | 0.00 | 0.00 |
| scratch | scratch | 1 | 2628.18 | 2628.18 |
| dent | OK | 1 | 0.00 | 0.00 |
| dent | chip | 1 | 3132.00 | 3132.00 |
| dent | dent | 1 | 19567.00 | 19567.00 |
| dent | scratch | 1 | 0.00 | 0.00 |
| chip | OK | 1 | -75.71 | -75.71 |
| chip | chip | 1 | 257.54 | 257.54 |
| chip | dent | 1 | -75.71 | -75.71 |
| chip | scratch | 1 | -75.71 | -75.71 |

> 注意：当前两套规则包的 `threshold.scratch` 和 `threshold.dent` 都是 0，只要检出候选区域就判 NG；`chip` 才有非零阈值，可以做阈值倍率扫描。

