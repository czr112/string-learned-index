# R259 收紧版定版记录

2026 年 12 月 7 日，定版为 `r259_untracked_growth_final`。这一版保留大页块池尾段的槽缓存准入保护，并让符合条件的槽目录外大页在 arena 需要搬迁时一次预留到已有容量上限。[定版清单](release.json) · [完整数据](results.json)

## 相对原版 R259 的完整补丁

完整补丁可以从原版 R259 一次应用，包含 `local_index.hpp`、`local_page_ops.hpp` 以及该快照的源码锁、适配器和构建清单。在干净的 R259 副本通过正向应用和反向预检，所得 45 个文件与实测收紧版逐字节一致。[完整补丁](r259-untracked-growth.patch) · [补丁核验](../../../builds/tranco_f2_fast_20261114/evidence/dec07_r259_untracked_release/patch-verification.json)

| 标识 | SHA-256 |
| --- | --- |
| 原版 R259 源码锁 | `ce97f46612c6cf3def45ba910a1cce9e286c1364d4712b95e4125572ba76593a` |
| 上一冻结版源码锁 | `f220bcddb80b2e6ba53783eda0bb9bb4dead681fd16d1d77fb07d262c825a76d` |
| 收紧版定版源码锁 | `550baff8cb5d596b282978b8d4418a3e4c53b21cb05891e4fd0a29b3fd760e5b` |
| 完整补丁 | `c0cbb507840e7ebf3fde791ec6571f076cb9cd5283dc1ccce2743ce936007074` |

从补丁所得的定版快照使用 GCC 15.2 Release 配置重建，长纯插与四条混合轨迹的请求结果和终态均与已核验结果一致。此前的四项 ASan／UBSan 功能测试和五条完整轨迹回放通过。[定版源码锁](../../../builds/tranco_f2_fast_20261114/r259_untracked_growth_final/SOURCE_LOCK.json) · [重建验收](../../../builds/tranco_f2_fast_20261114/evidence/dec07_r259_untracked_release/rebuild-verification.json) · [Sanitizer 功能测试](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_untracked_san/summary.json) · [Sanitizer 轨迹回放](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/sanitized/summary.json)

## CPU 12 长纯插复测

基线为上一冻结的缓存准入版。Tranco 262K 长纯插从 131,072 条初始记录开始，执行 128,000 次插入请求。CPU 12 复测独立换序，包含 30 个配对区组和 90 个进程，每进程重放 16 次。下表为每请求耗时变化的配对中位数及 95% 区间，负值表示耗时减少。[复测计划](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/untracked_reconfirm_cpu12/plan.json) · [复测汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/untracked_reconfirm_cpu12/summary.json)

| 对比 | CPU 12 耗时变化 |
| --- | ---: |
| 收紧版 / 上一冻结版 | −2.21% [−6.47%, −0.09%] |
| 收紧版 / 同二进制重复对照 | −4.08% [−5.29%, −1.41%] |
| 收紧版 / 两个冻结版耗时的均值 | **−3.31% [−5.86%, −1.34%]** |
| 重复对照 / 上一冻结版 | −2.32% [−4.61%, +2.30%] |

此前 CPU 12 的 12 区组确认轮为 −3.22% [−6.19%, +12.54%]，CPU 11 的定向复测为 −6.28% [−7.90%, −2.31%]。路径计数表明，收紧版把 arena 扩容从 378 次降至 193 次，扩容复制字节从 4,799,311 降至 1,957,761，节省 59.21%，核心申请内存峰值增加 6,789 字节。[先前 CPU 12 结果](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/untracked_insert_cpu12/summary.json) · [CPU 11 结果](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/untracked_focus_cpu11/summary.json) · [扩容计数](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/work/untracked/tranco_262144_insert_proportional/summary.json)


## 四条定版负载的最终对比

原版 R259、上一冻结的缓存准入版和收紧版在同一区组配对计时，分别绑定逻辑 CPU 11 和 12。每核每条负载做 12 个区组，长读插每进程重放 32 次，短混合各 128 次，共 288 个计时进程。长读插按 80/20 读插比例重放 128,000 次请求，三个短混合各重放 2,000 次请求。表中为每请求耗时的配对变化及 95% 区间。[CPU 11 原始汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec07_r259_untracked_release/direct_cpu11/summary.json) · [CPU 12 原始汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec07_r259_untracked_release/direct_cpu12/summary.json)

| 负载 | 对原版 R259，CPU 11 | 对原版 R259，CPU 12 | 对上一冻结版，CPU 11 | 对上一冻结版，CPU 12 |
| --- | ---: | ---: | ---: | ---: |
| Tranco 262K 长读插 | −7.54% [−10.59%, −5.19%] | −9.13% [−10.89%, −6.74%] | +1.07% [−2.06%, +7.41%] | −1.92% [−4.85%, +1.09%] |
| Tranco 16K Zipf 混合 | +0.75% [+0.18%, +3.04%] | +0.08% [−0.57%, +1.12%] | +0.60% [−0.35%, +2.73%] | −0.30% [−0.68%, +0.45%] |
| Tranco 16K Hotspot 混合 | +0.53% [−1.68%, +1.29%] | +0.23% [−2.76%, +1.48%] | −0.45% [−2.63%, +0.03%] | +0.25% [−0.29%, +2.65%] |
| Words 16K Hotspot 混合 | −1.66% [−2.09%, −1.38%] | −1.96% [−2.23%, −1.66%] | +0.55% [+0.00%, +0.87%] | +0.53% [+0.15%, +1.12%] |

相对原版 R259，长读插两轮少用 7.54% 和 9.13% 的时间，Words Hotspot 两轮少用 1.66% 和 1.96%。Tranco Zipf 在 CPU 11 慢 0.75%，CPU 12 的区间涵盖持平。相对上一冻结版，Words Hotspot 的同场点估计慢 0.55% 和 0.53%，此前含重复冻结对照的两轮区间均涵盖持平。[此前 CPU 11 回测](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/untracked_guards_cpu11/summary.json) · [此前 CPU 12 回测](../../../builds/tranco_f2_fast_20261114/evidence/dec07_arena_optimization/untracked_guards_cpu12/summary.json)

## 应用和复测

从工作区根目录运行以下命令，`$target` 使用尚不存在的目录。

```powershell
$base = 'builds/tranco_f2_fast_20261114/parity_writable_slots_for_wide_diverse_roots'
$target = 'builds/r259-untracked-from-r259'
$patch = '07_Eval_Integration/results/r259_untracked_growth_final_20261207/r259-untracked-growth.patch'
if (Test-Path -LiteralPath $target) { throw '请使用新的输出目录' }
Copy-Item -LiteralPath $base -Destination $target -Recurse -ErrorAction Stop
git -c core.autocrlf=false -c core.safecrlf=false apply --check "--directory=$target" --whitespace=nowarn $patch
if ($LASTEXITCODE -ne 0) { throw '补丁预检失败' }
git -c core.autocrlf=false -c core.safecrlf=false apply "--directory=$target" --whitespace=nowarn $patch
```

四条负载可使用同一套已核验二进制和三臂配对脚本复测。[测量脚本](measure_final.py)
