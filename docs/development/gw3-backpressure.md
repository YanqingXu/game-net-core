# GW3 背压与过载隔离

在 `4da3cfb` 和保留的 GW0–GW2 工作区上，[GW1 消费者](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)新增五个独立进程，覆盖 [GW0 验收矩阵](gw0-gateway-lifecycle.md)的 GW3-01 至 GW3-04。使用安装包公开接口，未改动库实现、公开头文件或导出目标。HP0 保持暂停。

## 回归场景

| 矩阵 | CTest | 触发与对照 |
|---|---|---|
| GW3-01 | [gateway.slow-reader](../../tests/cmake/gateway_install_consumer/TcpPressure.cpp) | 一名玩家停读，另一网络线程的玩家完成三次往返。前后均确认读暂停。慢端读完后两人各完成一次新请求 |
| GW3-02 | [gateway.queue-limits](../../tests/cmake/gateway_install_consumer/LogicPressure.cpp) | 外部生产者向独立逻辑线程提交。分别触发条数、累计字节和单条载荷上限，验证拒绝、处理顺序和恢复 |
| GW3-02 | [gateway.queue-tcp](../../tests/cmake/gateway_install_consumer/main.cpp) | 真实 TCP 连接共用容量为一条的逻辑队列。请求 1 保留，请求 2 被拒且只关闭对应连接。请求 1 和恢复后的请求 3 均收到正确回复 |
| GW3-03 | [gateway.broadcast-limits](../../tests/cmake/gateway_install_consumer/BroadcastPressure.cpp) | 两个真实 TCP 目标分别由两个网络线程持有。逐项验证任务、字节、全局字节及投递拒绝，核对部分预留回滚、健康目标实收及双目标复用 |
| GW3-04 | [gateway.handoff](../../tests/cmake/gateway_install_consumer/HandoffPressure.cpp) | 三轮分别填满网络到管理、逻辑到管理、管理到网络的目标普通队列。核对明确的 QueueFull、控制关闭、会话终态及健康连接恢复 |

### 慢读期间的证据

[网关](../../tests/cmake/gateway_install_consumer/Gateway.cpp)只在连接所属线程设置发送缓冲和读取暂停状态。低水位 16 KiB，高水位 64 KiB。慢端接收缓冲请求值为 16 KiB。测试在逻辑线程生成 4 MiB 载荷，每块带序号。加上帧头共 4,194,308 字节，按至多 16 KiB 一段提交。每段都要获得接纳，对端独立构造预期数据并逐字节核对。

Windows 开发试跑中，单次提交 512 KiB 和 4 MiB 都出现过高水位回调到达时读暂停已解除。最终方案保留高水位回调检查，并在健康玩家连续收发前后直接查询慢端线程。两次均要求慢端暂停、待发送量至少 64 KiB，且只有一个网络循环达到该值。读完后等待共享预算全部归零，重新核对连接已恢复读取。

连接上限为帧长加 4 KiB，循环上限再加 4 KiB，服务器上限为两倍循环上限，全局上限为两倍服务器上限。四级分别核对峰值、当前值和拒绝计数。各级按独立快照核对，避免在并发写完成时假定存在同一时刻的总和。最终两个连接、两个循环、服务器和全局占用均为零。

### 逻辑队列和广播

逻辑容量对照使用三条命令、累计八字节、单条六字节的限制。三条共三字节和两条共八字节分别拒绝额外一字节，空队列拒绝七字节。受理的命令每个 tick 最多处理一条，按请求号和内容核对。每组排空后都能重新提交六字节。TCP 用例另验拒绝请求没有进入处理器，断连清理后原命令仍在队列中。

广播先在暂停的 N1 上保留一个八字节任务，再尝试七字节任务。下表为拒绝发生时的历史峰值。每次拒绝返回后，当前占用都必须立即回到一个任务、八字节。

| 拒绝原因 | N1 任务峰值 | N1 字节峰值 | 全局字节峰值 |
|---|---:|---:|---:|
| OwnerOutstandingTaskLimit | 1 | 8 | 8 |
| OwnerOutstandingByteLimit | 2 | 8 | 8 |
| GlobalOutstandingByteLimit | 2 | 15 | 8 |
| DispatchQueueFull | 2 | 15 | 15 |

放开 N1 前，N2 先收到六字节帧。原任务完成后所有预留归零，两个目标再各收到七字节帧。四组共接纳并实收 16 次，拒绝 4 次。普通队列饱和组还清点全部填充任务。

### 投递失败后的所有权

M 表示管理循环，L 表示逻辑循环，N 表示网络循环。每轮只有一条故障连接，另一条连接在队列恢复后完成真实往返。普通投递失败时检查 `requestClose(Overloaded)` 的接纳结果，并在原 N 验证实际关闭原因为 `ForcedShutdown`。立即拒绝的会话操作没有回调，已接纳的每项操作在 M 上获得一次终态。

| 故障方向 | 绑定回调 | 心跳回调 | 离线回调 | M 补偿离线 |
|---|---:|---:|---:|---:|
| N → M | 2 | 1 | 1 | 1 |
| L → M | 2 | 2 | 1 | 1 |
| M → N | 2 | 2 | 2 | 0 |

前两轮 M 已饱和，连离线通知也被拒绝。测试用一个预留的原子槽保存原传输标识，M 通过预先安装的定时器复核端点关闭并移除旧索引。结束时撤销定时器，清点回调、弱引用、连接和会话。此槽只覆盖每轮一条故障连接，多连接同时过载需要另行设计和验证。独立只读复审未发现本阶段阻断项。

## 复现与范围

沿用 [GW1 安装步骤](gw1-gateway-consumer.md)。有现成安装前缀时可直接运行以下命令。

```sh
python tools/run_gateway_consumer.py --prefix out/gw3-local/prefix --evidence-dir out/gw3-local/evidence
```

[执行入口](../../tools/run_gateway_consumer.py)在 GW3 阶段复制九个工程文件。[GW4](gw4-concurrent-shutdown.md) 起复制十二个文件到全新目录，[CI 汇总校验](../../tools/verify_ci_evidence_set.py)要求两端各 23 项指定用例实际运行。复查历史归档可接受两端各四项、各十项、各十五项或都没有网关报告，拒绝单边、混版、替换用例和跳过执行。默认套件与原安装包检查单独统计。

## 本地验收

| 环境 | 网关 | 额外重复 | 原默认套件 | 原安装包检查 |
|---|---:|---:|---:|---:|
| Windows IOCP，MSVC 19.52 Release | 15/15 | 450/450 | 141/141 | 2/2 |
| WSL2 Ubuntu 22.04 epoll，GCC 14.3 Release | 15/15 | 450/450 | 141/141 | 2/2 |
| WSL2 Ubuntu 24.04，GCC 13.3 Debug ASan/UBSan，含泄漏检查 | 15/15 | 150/150 | 未运行 | 未运行 |
| WSL2 Ubuntu 24.04，GCC 13.3 Debug TSan | 15/15 | 150/150 | 未运行 | 未运行 |

每端 Release 额外重复 30 轮。健康玩家三次往返前后各取一次慢端快照。Windows 的 60 个暂停快照均有 4,128,772 字节待发送，Linux 的 60 个暂停快照均有 4,161,540 字节待发送。该数值是本次观测结果。通过条件取决于是否达到高水位、是否保持暂停以及恢复后能否收发和清零。

四套独立消费者使用本轮新构建的安装包，关闭内部测试、实验目标及基准。原默认套件与两项安装包检查沿用同源 GW0 构建复跑。另用 Windows Ninja、Visual Studio 18 2026 x64 和 Linux 受限并行入口分别完成一次临时目录构建，每份报告均为 15/15。Visual Studio 提示临时目录可能影响增量构建，当前每次均为全新构建。

公开 API 清单验证及 37 项仓库检查通过。对照 [NS5 评审基线](../../api/baselines/v0.3.1-ns5-reviewed.json)，同一兼容线没有变更，无需兼容性决策或稳定接口复审。以上为本地开发验证，未触发远端 CI，未覆盖 GW4 并发停服和 GW5 长时间运行。
