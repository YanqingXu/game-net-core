# 换连首轮的 TCP 发送成本

2026-12-12 · [主线 7e6bc57](https://github.com/YanqingXu/game-net-core/commit/7e6bc57396e3b6a6e09438bb159b8c88e8e38e16) · Linux io_uring 实验安装包

**保留当前 Hub 行为。** 换连后首轮的主要增量出现在新连接的 peer 发送调用期间。
在临时安装包上调整一次 TCP 确认策略使完整请求的首轮 P99 下降约 7%–11%，
但真实拆包时后半帧多等约 40 ms。候选在两台主机都未通过拆包检查。
没有改动主线的生产代码、默认后端或公开 API。

## 原生复测

[发送与栈采样任务](https://github.com/YanqingXu/game-net-core/actions/runs/48977469689)在两台原生
Ubuntu 24.04 主机上运行。两台都使用 Linux 7.0.0-1020-azure，分别把 owner 和 peer
固定在不同物理核上的 CPU 0、2。固定 [历史基准 6505e75](https://github.com/YanqingXu/game-net-core/commit/6505e753a135f5141122f3b30851fd6a7e3c8303)，
只更新被测安装包。主线 Core、Hub、默认后端及计分工作量均保持原样。
这是开发诊断，不能替代 HP0 固定实验室基线。

每次运行维持 256 条活跃连接，32 个待处理 Accept。初始 100 轮之后换连四波，
每波按原顺序替换 64 条连接，再回显 100 轮。每条连接每轮发 64 字节，
合计 128,000 个 RTT。每波取首轮减去同波其余 99 轮的中位数，
再取四波中位数。表格是每台主机各 12 次计分结果的中位数。
每轮 P99 取该轮 256 个 RTT 的第 254 个。全程 P99.9 保留全部 500 轮。

每台主机采用四种模式，每种先预热一次。每四个计分循环轮换一次完整的执行顺序。

- `control` 使用原计分程序，清算结束后导出原始 RTT。
- `split` 只在轮次边界与发完最后一个请求时读线程时钟和运行队列等待。
- `send` 另记每个 peer 的发送调用次数及从发起到返回的耗时。用相同连接位置做对照。
- `stacks` 在独立运行中对两条线程采集 CPU 调用栈，用单调时钟匹配发送窗口。栈样本不参与基准计分。

| 主机 | control 首轮 P99 增量 | split 发送增量 | peer CPU 增量 | owner CPU 增量 | 发完到收齐增量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| EPYC 7763 | 246.5 µs | 238.5 µs | 240.2 µs | 218.9 µs | 71.6 µs |
| Xeon 8573C | 172.0 µs | 169.2 µs | 171.5 µs | 158.0 µs | −7.8 µs |

两台主机的 control 都有 12/12 次首轮 P99 增量为正。发送阶段两线程排队增量的
中位数均为零。两线程可以同时执行，CPU 包含内核工作，不能把两列相加。
P99 与一轮收齐的耗时也不可相加。原计分中，首轮贡献了 EPYC 的 21/1549 和
Xeon 的 203/1556 个尾部回显，不能用首轮现象解释全部 P99.9。

| send 逐次计时 | 首轮 256 次调用合计增量 | 新 64 条合计 | 保留 192 条合计 | 新连接平均每条增量 | 保留连接平均每条增量 |
| --- | ---: | ---: | ---: | ---: | ---: |
| EPYC 7763 | 250.6 µs | 236.1 µs | 7.4 µs | 3,688 ns | 39 ns |
| Xeon 8573C | 177.5 µs | 117.6 µs | 58.5 µs | 1,838 ns | 305 ns |

24 次逐调用计分运行每次恰好 128,000 次 send，没有因短写增加调用次数。
新旧连接按每波实际替换的槽位分组。先在每轮组内求和，各组独立取中位数，
因此各列之和可能与总量不同。调用区间外的发送阶段增量分别为 0.20 和 0.38 µs。

## 调用栈线索

两台主机的首轮发送区间中，peer 有 495/503 个样本的栈顶在内核，480/503 命中
TCP 发送路径。owner 对应为 482/502，272/502 命中 ring 提交路径。
在两侧合计的 1,005 个首轮样本里，41 个栈包含 `tcp_send_ack` 或
`__tcp_send_ack`，另外 99 轮共 88,189 个样本中没有命中。
同一栈只计一次。采样不等于报文计数，也不能据此算出独立 ACK 的耗时比例。
[逐次计分](benchmark_results/2026-12-12-uring-first-wave/first-wave.csv)、
[栈分组](benchmark_results/2026-12-12-uring-first-wave/tcp-ack-stacks.csv)及
[归档摘要](benchmark_results/2026-12-12-uring-first-wave/first-wave.json)可直接核对。

## 一次性确认提示的配对试验

[第二轮原生任务](https://github.com/YanqingXu/game-net-core/actions/runs/48978756347)在新分配的
两台 Ubuntu 主机上各自完成基线和候选的配对。两轮主机型号不同，只在同一台主机
上比较两个配置。两份 Release 安装包锁定同一提交，Core 静态库逐字节相同。
[候选补丁](../../benchmarks/io_uring/first_wave/ack.patch)只对临时 Hub 副本生效。
在 owner 的 Accept 回调检查监听状态和回调有效性后，移交连接前对已接纳的描述符
调用一次 `setsockopt(TCP_QUICKACK, 0)`。[Linux tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html)
说明这是暂时的模式切换，后续协议处理仍能改变它。

每台每版每种模式先预热一次。原始计分与逐次发送各计 12 对，拆包计 4 对。
基线与候选交替先跑。每次运行先算四波首轮 P99 的中位数，以下百分比按配对
计算 `100 × (候选 / 基线 − 1)` 后取中位数。区间为 10,000 次配对重采样的
95% 区间。两列绝对值各自取中位数。

| 主机 | 基线首轮 P99 | 候选首轮 P99 | 配对变化及区间 | 全程 P99.9 配对变化及区间 |
| --- | ---: | ---: | ---: | ---: |
| EPYC 9V74 | 2,199.0 µs | 1,963.8 µs | −10.79% [−11.06%, −10.28%] | −1.43% [−6.66%, +7.79%] |
| Xeon 8370C | 1,413.8 µs | 1,313.0 µs | −7.18% [−8.32%, −5.72%] | −3.90% [−18.36%, +2.29%] |

24 对的完整请求首轮 P99 都降低。逐次发送对照中，新连接组的首轮额外耗时分别
减少 241.2 和 123.6 µs，保留组变化为 −6.9 和 +7.0 µs。这说明首轮的部分额外开销
与接收侧确认策略有关。全程 P99.9 的两组区间均跨零，不足以宣称整体长尾改善。

| 原始计分配对变化 | EPYC 9V74 | Xeon 8370C |
| --- | ---: | ---: |
| 每份回显 owner CPU | −0.01% | +0.17% |
| 包含换连的吞吐量 | +0.02% | −0.03% |
| 最慢一波退役耗时 | −0.44% | +1.02% |
| 最慢一波容量恢复耗时 | −0.13% | +0.54% |
| 服务端关停耗时差 | −0.05 µs | +0.39 µs |

所有表格都通过原始工作量、逐字节回显、接纳和关闭计数、容量恢复、停止及
零残留校验。没有把插桩运行混入原始计分。

## 否决条件与拆包反例

[真实 Hub 拆包对照](../../benchmarks/io_uring/first_wave/fragment.patch)在初始批次
第一条连接上把首个 64 字节请求拆成两次 32 字节写入。此时只有这一份请求在途。
应用在 owner 上按连接缓存，收到完整帧才应答。peer 等待 owner 确认已收到前半帧，
再发后半帧。计时从第二次写入前开始，到 owner 观察到 64 字节结束。
跨线程只使用原子时间戳和到达标记，所有 Hub 操作仍归 owner。该测试是独立的
语义反例，不能将其等待计入换连计分。

| 主机 | 默认后半帧交付 | 候选后半帧交付 | 4 对中最小额外等待 | 裁决 |
| --- | ---: | ---: | ---: | --- |
| EPYC 9V74 | 20.70 µs | 39.77 ms | 39.65 ms | 拒绝 |
| Xeon 8370C | 20.09 µs | 39.77 ms | 39.69 ms | 拒绝 |

独立的[普通 TCP 回环对照](../../benchmarks/io_uring/first_wave/split_request.py)
每台每种组合各计 12 次。默认 peer 下，候选的后半帧中位数为 40.45 和
40.52 ms。仅在发送端打开 `TCP_NODELAY` 后，候选降至 15.5 和 10.4 µs。
该对照支持延迟确认与发送端小写入合并相互作用的解释。服务端无法要求所有
外部客户端都设置这一选项。运行时保持原有策略。

采集前设定的诊断拒绝条件为后半帧中位数增加超过 1 ms 且大于基线的两倍。
这是此处识别严重停顿的实验条件。工作流成功表示数据完整并可重放。
本次两个 `split_guard` 均为 false，禁止据此推广。见[全部配对记录](benchmark_results/2026-12-12-uring-first-wave/ack-pair.csv)
和[差值、区间与复核摘要](benchmark_results/2026-12-12-uring-first-wave/ack-pair.json)。

## 重放

诊断分支 `codex/io-uring-first-wave-cost` 在 [6febc4b](https://github.com/YanqingXu/game-net-core/commit/6febc4b747233a0cf57426bc4ca8cc5a641406a7)
完成归因采集，在 [2b1eb03](https://github.com/YanqingXu/game-net-core/commit/2b1eb0356b5946cccc1eb943dd76149933e347f9)
完成确认策略配对。合计 228 次 Hub 运行，包含 20 次预热，保留 208 次计分。
原生任务归档设置为保留 30 天，提交的 CSV 与 JSON 保留逐次统计和清单摘要。
主线 [Windows、Linux 与 Sanitizer 回归](https://github.com/YanqingXu/game-net-core/actions/runs/48972811213)
针对原版 `7e6bc57`，不覆盖被否决的临时配置。

在本分支根目录用 Python 3.11 或更高版本运行。将 `observer` 指向
`6505e75` 的干净检出。下载后可在 Windows 或 Linux 上离线复算。
如需重新采集，手动运行 `io-uring-cpu-attribution.yml` 并选用本诊断分支的
`first-wave` 或 `ack-pair` 模式。固定库和基准提交不变，新的 driver 应填写
该次运行的完整提交号。

```sh
set -eu
scripts=benchmarks/io_uring/first_wave
observer=out/observer-6505e75
git clone --no-checkout https://github.com/YanqingXu/game-net-core.git "$observer"
git -C "$observer" checkout --detach 6505e753a135f5141122f3b30851fd6a7e3c8303
python3 -B "$scripts/test_first_wave.py"
python3 -B "$scripts/test_ack_pair.py"
for mode in first-wave ack-pair; do
    if [ "$mode" = first-wave ]; then
        run=48977469689
        driver=6febc4b747233a0cf57426bc4ca8cc5a641406a7
    else
        run=48978756347
        driver=2b1eb0356b5946cccc1eb943dd76149933e347f9
    fi
    for repeat in 1 2; do
        gh run download "$run" -R YanqingXu/game-net-core \
            -n "$mode-$run-1-repeat-$repeat" -D "out/$run/repeat-$repeat"
    done
    python3 -B "$scripts/export.py" --mode "$mode" --driver "$driver" \
        --observer "$observer" --run "out/$run" --output out/first-wave-tables
done
for file in first-wave.csv first-wave.json ack-pair.csv ack-pair.json tcp-ack-stacks.csv; do
    cmp "out/first-wave-tables/$file" "docs/development/benchmark_results/2026-12-12-uring-first-wave/$file"
done
```

在最后一次 `ack-pair` 复算命令上加 `--require-no-stall` 会在校验和导出之后执行
拆包门禁。当前归档应返回非零状态并报告 `REJECT: first split frame stalled`。
