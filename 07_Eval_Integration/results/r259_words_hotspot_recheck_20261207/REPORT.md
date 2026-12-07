# Words Hotspot 的 0.5% 回退复测

2026 年 12 月 7 日

**约 0.5% 的小幅回退已复现。** Words 16K Hotspot 相对上一冻结版的两个对照，在 CPU 11 和 12 上的每请求耗时分别增加 0.50% 和 0.46%，两个 95% 区间均在慢的一侧。当前定版及其源码、二进制和交付物哈希通过冻结检查。[当前定版清单](../r259_untracked_growth_final_20261207/release.json) · [完整数据](results.json)

## 配对复测

复用定版时的同一条 Words Hotspot 轨迹、相同二进制和可写参数。每条轨迹以 8,192 条记录起步，包含 2,000 次请求。每核独立换序 72 个区组，每区组包含当前定版及两次同二进制的上一冻结版。三组使用等长编号路径，每进程重放 128 次。两轮共 432 个进程，结果与终态校验一致。[CPU 11 原始汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec07_words_hotspot_recheck/cpu11/summary.json) · [CPU 12 原始汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec07_words_hotspot_recheck/cpu12/summary.json)

按每进程的每请求平均耗时计算区组内比值，再取配对比值的中位数。正值表示耗时增加，方括号为 95% 区间。

| 对比 | CPU 11 | CPU 12 |
| --- | ---: | ---: |
| 当前定版 / 两个上一冻结版对照的均值 | **+0.50% [+0.28%, +0.80%]** | **+0.46% [+0.19%, +0.69%]** |
| 当前定版 / 上一冻结版 | +0.42% [+0.28%, +0.65%] | +0.57% [+0.41%, +0.82%] |
| 当前定版 / 重复上一冻结版 | +0.67% [+0.45%, +0.89%] | +0.43% [+0.31%, +0.60%] |
| 重复上一冻结版 / 上一冻结版 | −0.05% [−0.29%, +0.27%] | +0.19% [+0.01%, +0.38%] |

定版时三版同场测出的 +0.55% 和 +0.53% 均落在扩大样本后的区间内。按六区组完整轮换为单位抽样，两个主对比区间仍在慢的一侧。每进程去掉前 32 次重放后，点估计仍为 +0.38% 和 +0.35%。[上一轮 CPU 11 汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec07_r259_untracked_release/direct_cpu11/summary.json) · [上一轮 CPU 12 汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec07_r259_untracked_release/direct_cpu12/summary.json) · [分段与整轮抽样数据](results.json)

两版这条轨迹的 arena 扩容均为 1 次，扩容复制量均为 9,606 字节，核心申请内存峰值均为 417,259 字节。耗时差异的具体来源尚未定位。[上一冻结版路径计数](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/guard_work/summary.json) · [定版路径计数](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/untracked_guard_work/summary.json)

## 复现

从工作区根目录运行，使用新的输出目录。[测量脚本](recheck_words.py)

```powershell
$driver = '07_Eval_Integration/results/r259_words_hotspot_recheck_20261207/recheck_words.py'
python -B $driver builds/words-recheck-cpu11 --cpu 11 --seed 2026431200 --blocks 72
python -B $driver builds/words-recheck-cpu12 --cpu 12 --seed 2026431300 --blocks 72
```
