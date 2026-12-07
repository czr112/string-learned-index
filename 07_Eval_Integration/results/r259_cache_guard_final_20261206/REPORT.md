# R259 缓存准入版定版记录

2026 年 12 月 7 日，收紧版接替本版成为当前定版。[收紧版定版记录](../r259_untracked_growth_final_20261207/REPORT.md)

2026 年 12 月 6 日定版，版本目录 `r259_block_tail_cache_guard`。长读插相对原版 R259 两轮分别少用 **7.63% 和 8.56%** 的时间。三个短混合负载的耗时变化中位数均在 **±0.85%** 以内。[完整补丁](r259-cache-guard.patch) · [结果数据](results.json)

## 完整补丁

补丁以原版 R259 为起点。符合大页尾段扩容条件的页，只有当前未使用直接槽缓存时才走新增的准入路径。补丁包含两个实现文件，以及定版快照对应的源码锁、适配器版本和构建清单。[原版源码锁](../../../builds/tranco_f2_fast_20261114/parity_writable_slots_for_wide_diverse_roots/SOURCE_LOCK.json) · [定版源码锁](../../../builds/tranco_f2_fast_20261114/r259_block_tail_cache_guard/SOURCE_LOCK.json)

| 标识 | SHA-256 |
| --- | --- |
| R259 源码锁 | `ce97f46612c6cf3def45ba910a1cce9e286c1364d4712b95e4125572ba76593a` |
| 缓存准入版源码锁 | `f220bcddb80b2e6ba53783eda0bb9bb4dead681fd16d1d77fb07d262c825a76d` |
| 完整补丁 | `24d1347faa9a70fe0de0e8ad48cb3ef6597d967346e9c2968c617815e1aac5ef` |

在干净的 R259 副本上通过 `git apply --check` 和应用检查，所得 45 个文件与定版快照逐字节一致。用同一套 GCC 15.2 Release 配置从补丁结果重建，四条轨迹的响应校验和与终态均与已验证结果一致。定版快照此前也通过四项 ASan／UBSan 测试。[补丁核验](../../../builds/tranco_f2_fast_20261114/evidence/dec06_r259_cache_guard_release/patch-verification.json) · [重建与回放核验](../../../builds/tranco_f2_fast_20261114/evidence/dec06_r259_cache_guard_release/rebuild-verification.json) · [Sanitizer 结果](../../../builds/tranco_f2_fast_20261114/evidence/dec05_r259_zipf_guard_san/summary.json)

## 长读插和三个短混合负载

主测与确认轮分别绑定逻辑 CPU 11 和 12。每轮每条轨迹运行 16 个配对区组，长读插每进程重放 32 次，短混合每进程重放 128 次。两个对照使用同一 R259 二进制，三者共 384 条进程记录纳入表中。指标为装载后的每请求耗时，表中给出配对比值中位数换算的变化率及 95% 区间，负值表示节省耗时。[主轮原始汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec05_r259_zipf_guard_main/summary.json) · [换核原始汇总](../../../builds/tranco_f2_fast_20261114/evidence/dec05_r259_zipf_guard_confirm/summary.json)

| 负载 | CPU 11 对 R259 | CPU 12 对 R259 | CPU 11 对重复 R259 | CPU 12 对重复 R259 |
| --- | ---: | ---: | ---: | ---: |
| Tranco 262K 长读插 | −7.63% [−9.63%, −6.47%] | −8.56% [−9.53%, −5.75%] | −8.46% [−9.56%, −6.42%] | −8.39% [−9.83%, −6.01%] |
| Tranco 16K Zipf 混合 | +0.36% [−0.78%, +0.87%] | +0.42% [−0.19%, +1.56%] | −1.03% [−1.43%, −0.46%] | −0.34% [−1.43%, +1.11%] |
| Tranco 16K Hotspot 混合 | +0.45% [−0.62%, +1.62%] | +0.84% [+0.13%, +1.63%] | +0.52% [−0.98%, +1.25%] | +0.05% [−0.86%, +0.76%] |
| Words 16K Hotspot 混合 | −0.69% [−1.59%, +0.07%] | −0.23% [−0.90%, +0.56%] | −0.17% [−0.76%, +0.84%] | +0.04% [−0.30%, +0.48%] |

长读插从 131,072 条记录开始，执行 128,000 次请求，读插比为 80/20。三个短混合均从 8,192 条记录开始，执行 2,000 次请求。Tranco Hotspot 在 CPU 12 对原版慢 0.84%，同轮对重复原版为 +0.05%，区间涵盖持平。路径回放中，长读插保留 191 次首次尾段扩容，三个短混合的槽缓存检查次数与 R259 一致。四条轨迹的核心申请内存峰值均与原版相同。[原版路径回放](../../../builds/tranco_f2_fast_20261114/evidence/dec05_r259_zipf_paths/summary.json) · [定版路径回放](../../../builds/tranco_f2_fast_20261114/evidence/dec05_r259_zipf_guard_paths/summary.json)

Tranco 16K 专项中，两轮独立装载分别少用 1.36% 和 1.43% 的时间。原 Zipf 混合轨迹在进程内重复时，装载均值增加 0.51% 和 1.15%，较慢的区间集中在第 9–32 次重放，具体成因仍待定位。[装载专项报告](../r259_zipf_bulk_load_20261206/REPORT.md)

## 应用到 R259 副本

在工作区根目录运行，将 `$target` 指向新的输出目录。

```powershell
$base = 'builds/tranco_f2_fast_20261114/parity_writable_slots_for_wide_diverse_roots'
$target = 'builds/r259-cache-guard-from-r259'
$patch = '07_Eval_Integration/results/r259_cache_guard_final_20261206/r259-cache-guard.patch'
if (Test-Path -LiteralPath $target) { throw '请使用新的输出目录' }
Copy-Item -LiteralPath $base -Destination $target -Recurse -ErrorAction Stop
git -c core.autocrlf=false -c core.safecrlf=false apply --check "--directory=$target" --whitespace=nowarn $patch
if ($LASTEXITCODE -ne 0) { throw '补丁预检失败' }
git -c core.autocrlf=false -c core.safecrlf=false apply "--directory=$target" --whitespace=nowarn $patch
```
