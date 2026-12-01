# io_uring 槽分配与连接退役的原生性能证据 · 2026-12-01

主线基准 `f016487e2b100e76d0c157e295bb7c26f60056ab`。本次从已保留的运行文件离线复算，未产生新跑分。

## 主线已采用的两项优化

- **#44 合并为 `db7b0b8`。** 在 owner 回调中将 Send 与后续提交合批，短提交取得进展时继续提交剩余项。历史单因素实验的候选/消费者是 `d72f071`。在 32,768 个稳态回显内，两臂各提交 65,536 个 SQE，`io_uring_enter` 从 65,536 次降为 32,768 次。15 个配对区块的吞吐中位变化为 +2.768%，每次回显的 owner CPU 为 −2.693%。合并版本的短提交另有合同记录，保留目录 `pr44-review` 的 before 日志在重新提交 Recv 后的 cancel 断言失败，after 日志记录三次“请求 2、提交 1”。性能数字归属历史单因素实验。[原生实验](https://github.com/YanqingXu/game-net-core/actions/runs/45336441480) · [版本化说明](https://github.com/YanqingXu/game-net-core/blob/66a106fe3c972d3642fcc15857b9daaab728e265/docs/development/io_uring_benchmark.md#native-factorial-experiment)
- **#45 合并为 `f016487`。** Engine 从定长空闲链头取得一个 operation slot，省去提交时扫描占用槽的工作。只有取走对应代际的终结通知才把槽还回链头。原生实验比较 `db7b0b8 → 162c441`，消费者固定于 `162c441`，验证器为 `3bed739`。[原生运行](https://github.com/YanqingXu/game-net-core/actions/runs/46565204357)

## 复算结果与决策

每个 repeat 包含 12 个计分配对，编号 01–12；00 为预热。表中分别给出两个 repeat 的配对变化中位数。每项检查全部 24 个配对值以及各 repeat 的中位数、bootstrap 95% 区间。96 次计分稳态执行各有 262,144 个唯一的 E 帧身份，每个均在测量窗口内接纳、交付。每帧 4,096 B，单向回显为 1 GiB，原 runner 的双向吞吐口径为 2 GiB 除以窗口时长。owner CPU 按交付的回显个数归一化。

| 候选与指标 | repeat 1 | repeat 2 |
| --- | ---: | ---: |
| #45，每个回显的 owner CPU | −1.499% | −1.784% |
| #45，稳态吞吐 | +1.525% | +1.830% |
| Hub 跳过无关闭路由时的扫描，每个回显的 owner CPU | −3.798% | −3.490% |
| Hub，稳态吞吐 | +3.960% | +3.634% |
| Hub，四波换连中最慢一波的路由退役耗时 | **+8.138%** | **+1.412%** |

#45 的已归档合并区间为 CPU/echo [−2.001%, −1.184%]，原登记护栏未检出可重复回退。后继 Hub 候选为 `f016487 → 4cb2da4`，消费者 `4cb2da4`，原始运行验证器 `59b580a`，修正配对数的分析器 `03ee2ea`。其退役耗时的已归档合并区间为 [+1.739%, +11.059%]，已触发护栏。本轮复算各 repeat 的区间；跨 repeat 的区间引用 corrected 归档。保留 #45，Hub 候选继续留在实验分支。只有提出能解释并改善换连退役的变更，才值得对该候选再做原生 A/B。[原生运行](https://github.com/YanqingXu/game-net-core/actions/runs/46574957916) · [修正后的配对分析](https://github.com/YanqingXu/game-net-core/actions/runs/46576709274)

两项比较共用原生 Ubuntu 24.04.5、GCC 13.3、CMake 3.31.6、Release（`-O3 -DNDEBUG`）。#45 的 repeat 1 与 Hub 的两轮使用 Xeon 6975P-C、内核 7.0.0-1018-aws，owner / peer 固定在 CPU 0 / 1。#45 的 repeat 2 使用 AMD EPYC 9V74、内核 7.0.0-1020-azure，owner / peer 固定在 CPU 0 / 2。配对变化均在各自的 runner 内计算。

稳态为 64 连接、4 KiB 帧、4,096 轮、64 KiB 输出高水位、每轮 16 通知。每个 repeat 另有 8 对 timer 与 4 对 slow-close；本次复算覆盖表中稳态与换连指标。换连为 256 路由、4 波，每波替换 64 路，每路每波 100 次 64 B 往返。结论限于这些 hosted 短测。HP0 维持 `DEFER`，正式晋级仍需精确提交、固定原生 Linux/Windows、受控频率和完整观察量。[HP0 计划](../../plan.md#hp0成本账本与固定性能实验室未来推广门本轮-defer-收束)

## 证据位置与重放

本机证据根目录为 `C:/Users/PC/.codex/worktrees/io-uring-callback-send-batching/game-net-core/out`。下列两个子目录中的 `results/*-repeat-{1,2}/` 含 `host.json`、`manifest.json`、两臂的构建缓存及二进制、原始 `trials/` 和合同 XML。运行数据可从上方 Actions 运行定位。

| 证据目录 | 判定文件及 SHA-256 |
| --- | --- |
| `io-uring-operation-slot-validation` | `paired-decision.json` · `880db385493aee2af3ddcb319ead416bb71f550d995d531b15390f795bb6dd14` |
| `io-uring-hub-close-validation` | `corrected/paired-decision.json` · `1d843e3eb6008db88171bd36378caf8465ce5b2f47270aa58f06642341ded565` |

已对比两轮二进制及测量文件的清单哈希。#45 的 `installed_io_uring_acceptance` 从 `a2dc7dcd765395681b855f41ec94d3329dbc9ba7bfe5db8a2778dba5651ba398` 变为 `074f5d01b15247afa6ec809ab8b119703942bb9eed1603bffb3d962337f530b5`。Hub 的 `hub_churn` 从 `dd0762741e9d1b52c950bee6adbc81063ad64e8d95b576458a9ca83d95c2b308` 变为 `1155adc2d6176d3098ebc0e607c42df6ea5a60ea365b24b89e21fa9445ac7d01`。所有逐文件完整身份在各自的 manifest 中。

在本工作树根目录执行以下 PowerShell 命令。它运行本页的 Python 代码，逐对复核原始计数并以 0 退出。

```powershell
$note = Get-Content -Raw docs/development/2026-12-01-slot-performance-evidence.md
$replay = [regex]::Match($note, '(?ms)^```python\r?\n(.+?)^```').Groups[1].Value
$replay | py -3 -B - 'C:/Users/PC/.codex/worktrees/io-uring-callback-send-batching/game-net-core/out'
```

```python
import csv, hashlib, json, math, random, statistics, sys
from pathlib import Path
base = Path(sys.argv[1])
def read_json(path):
    return json.loads(path.read_text())
def steady(path, profile, host):
    with (path / "metrics.csv").open() as stream:
        row = {k: int(v) for k, v in csv.reader(stream)}
    begin, end = row["measure_begin_ns"], row["measure_end_ns"]
    assert 0 < begin < end <= row["stop_requested_ns"]
    assert [row["owner_cpu"], row["peer_cpu"]] == host["pinned_cpus"]
    peers, rounds = profile["connections"], profile["steady_rounds"]
    assert (peers, rounds, profile["frame_bytes"]) == (64, 4096, 4096)
    for ledger in ("accepted.csv", "received.csv"):
        seen = bytearray(peers * rounds)
        with (path / ledger).open() as stream:
            records = csv.reader(stream)
            next(records)
            for kind, peer, sequence, *times in records:
                first, last = int(times[0]), int(times[-1])
                if kind == "W":
                    assert 0 < first <= last <= begin
                    continue
                p, s = int(peer), int(sequence)
                assert kind == "E" and begin <= first <= last <= end
                assert 0 <= p < peers and 0 <= s < rounds
                index = s * peers + p
                assert not seen[index]
                seen[index] = 1
        assert all(seen)
    echoes = len(seen)
    bytes_in_both_directions = 2 * echoes * profile["frame_bytes"]
    return row["owner_cpu_ns"] / echoes, bytes_in_both_directions * 1e9 / (2**20 * (end - begin))
def churn(path, profile, host):
    row = read_json(path / "metrics.json")["measurements"]
    return (max(row["route_retirement_us"]),)
decision_hashes = {
    "operation-slot": "880db385493aee2af3ddcb319ead416bb71f550d995d531b15390f795bb6dd14",
    "hub-close": "1d843e3eb6008db88171bd36378caf8465ce5b2f47270aa58f06642341ded565",
}
cases = [
    ("operation-slot", "engine-slots-native-46565204357-1", "paired-decision.json",
     "steady", steady, ["owner_cpu_gain_pct", "throughput_regression_pct"]),
    ("hub-close", "hub-close-native-46574957916-1", "corrected/paired-decision.json",
     "steady", steady, ["steady_owner_cpu_gain_pct", "steady_throughput_regression_pct"]),
    ("hub-close", "hub-close-native-46574957916-1", "corrected/paired-decision.json",
     "churn", churn, ["churn_retirement_regression_pct"]),
]
for name, run, summary, case, values, keys in cases:
    root = base / ("io-uring-" + name + "-validation")
    assert hashlib.sha256((root / summary).read_bytes()).hexdigest() == decision_hashes[name]
    decision = read_json(root / summary)
    for repeat in (1, 2):
        trial = root / "results" / f"{run}-repeat-{repeat}" / "trials" / case
        manifest = read_json(trial.parents[1] / "manifest.json")
        for key, record in manifest["files"].items():
            binary = key.split("/")[-1] in ("installed_io_uring_acceptance", "hub_churn")
            metric_file = key.startswith(f"trials/{case}/") and key.endswith(("metrics.csv", "metrics.json", "received.csv", "accepted.csv"))
            if binary or metric_file or key == "host.json":
                assert hashlib.sha256((trial.parents[1] / key).read_bytes()).hexdigest() == record["sha256"]
        profile = manifest["profile"]
        host = read_json(trial.parents[1] / "host.json")
        pairs = [(values(trial / f"{i:02}-baseline", profile, host),
                  values(trial / f"{i:02}-candidate", profile, host))
                 for i in range(1, 13)]
        for j, metric in enumerate(keys):
            raw = [100 * (b[j] / a[j] - 1) for a, b in pairs]
            saved = decision["effects"][metric]["within_run"][repeat-1]
            assert len(saved["pair_deltas"]) == 12
            assert all(math.isclose(x, y, abs_tol=1e-9) for x, y in zip(raw, saved["pair_deltas"]))
            assert math.isclose(statistics.median(raw), saved["paired_median"], abs_tol=1e-9)
            rng = random.Random(20261201)
            samples = sorted(statistics.median(rng.choices(raw, k=12)) for _ in range(10000))
            interval = [samples[249], samples[9749]]
            assert all(math.isclose(x, y, abs_tol=1e-9) for x, y in zip(interval, saved["bootstrap_95"]))
            print(name, repeat, metric, round(statistics.median(raw), 6), interval)
```
