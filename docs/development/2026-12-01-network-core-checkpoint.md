# 网络核心工程检查点 · 2026-12-01

本阶段从真实 TCP 消费者定位并修复了两处问题：客户端错误地把一次读取当作完整回包，服务器析构时的最后一个 worker 尝试向已封口的 base 投递。实验性 io_uring 的一次可恢复零进展则通过了物理清算断言。性能部分复用原生运行，以相同工作量重算历史差值。

## 恢复位置

- 远端 `main`、本地 `origin/main` 均核实为 `f016487e2b100e76d0c157e295bb7c26f60056ab`，包含 #44 与 #45。原工作区 `G:/github/game-net-core` 位于 `codex/io-uring-hotpath-optimization@e7e3326`，接手前已有 `html/data-send-receive-call-chain/index.html` 修改。
- 本次工作树为 `G:/github/game-net-core/out/goal-main`，分支 `codex/echo-consumer-contract`。Windows 和 WSL 实验的原始材料位于相邻的 `../goal-evidence/`。从其他机器签出本分支后，可按各页给出的命令重建。原生性能材料另有 Actions 运行号与逐文件 manifest。
- 恢复时执行 `git status --short --branch`、`git log --oneline -5`、`git ls-remote origin refs/heads/main`。若 main 前进，先比较下列路径的 diff；只在源、合同或复核条件改变时重跑相应验证。

## 阶段清单与结果

| 顺序 | 验收条件 | 结果及依据 |
| --- | --- | --- |
| 1 · 未提交 SQE 的生命周期 | 一次零进展后拒绝新操作，已接纳身份各有终态，stopped 在物理余额归零后单次发布 | WSL2 控制进程与注入进程都通过；注入组的 `driveFailures` 恰为 1。库使用主线原始实现。[调用链、探针与 trace](2026-12-01-uring-zero-progress.md) |
| 2 · 消费者收发与关闭 | 示例能接收跨回调的完整字节流；慢读消费者恢复后可核对交付与余额 | 修复 `3c22218` 通过 IOCP 与 epoll 黑盒。广播和容量场景的实测范围及额外字节断言见[消费者记录](2026-12-01-tcp-profile-consumer.md)。 |
| 3 · 性能证据 | 核对二进制和负载身份，复算 #45 稳态收益与后继 Hub 的换连代价 | #45 在两个已测负载重复中均降低每次回显的 owner CPU。Hub 候选触发退役耗时护栏，继续留在实验分支。详见[原始数据、配对变化及重放](2026-12-01-slot-performance-evidence.md)。 |

**冻结源码**。生产代码及默认全量回归绑定 `6cb83386cc06fefe988ceb7c86418aacfe355395`。补验提交 `412380feb12126e874f1d6ce54eadaeff0f3a329` 只加强已有的实验性 Linux Engine 合同。原始容量测量及 io_uring 实验分别绑定各自记录中的源码和二进制。

| 本地提交 | 可单独审阅的内容 |
| --- | --- |
| `3c22218` | 修复命令行 echo 客户端，增加 Linux 与 Windows CI 黑盒 |
| `be1d4fd` | 手工运行的 io_uring 零进展探针和控制组 |
| `b5aa21e` | 原生性能档案的逐帧身份、分母和配对复算 |
| `269deed` | 慢读端逐字节检查和等待服务器完成关闭的消费者用例 |
| `6cb8338` | TcpServer 析构清理、同一断言的双平台红绿以及相应 intent |
| `412380f` | 核对旧通知经历槽位换代后的 payload 及每个 lease 的释放 |

**正式性能门**。本次直接查询 `gh api repos/YanqingXu/game-net-core/actions/runners`，注册数为 0；`gh run list --repo YanqingXu/game-net-core --workflow hot-path-benchmark.yml --limit 1` 返回空列表。下一次正式 HP0 执行需要同一源码提交、两台带 `gamenet-performance` 标签的固定原生 Linux/Windows runner、各自经过复核的 observer 路径和频率策略。资源就绪后先执行已有 workflow 的 preflight，再决定能否采样。

## 补验：调用方保留旧通知时的槽位换代

恢复时核对了远端 main 仍为 `f016487`、本地交接为 `2173acc`，上轮 21 份原件均匹配验收索引。原有 Engine 合同在四个槽位上连续复用 16 轮，所有轮次都发送 `q`，最后一次性释放 64 个通知。两代通知即使拿反，也可能满足“所有字节都是 q、所有 lease 最终释放”的旧断言。因此本次补验更改了预期数据和观测位置。[登记合同](../../tests/contract/io_engine/test_io_uring_completion_engine.cpp)

1. owner 通过 `enqueueRecv → flush → wait → publishTerminal` 得到终态通知。已解码而尚未取走的通知继续占槽；四槽均被占用时，新增 Recv 返回 `OperationLimit`。
2. `takeNextNotice` 核对槽位与代际后返还槽，旧通知携带 payload 和 lease 交给调用方。下一轮占满同一组槽时，用上一轮身份发起的 cancel 必须返回 `RejectedInvalid`。测试按完整身份匹配通知，允许任意完成顺序，每轮使用不同的字节。
3. `shutdown(0ms)` 返回 `Drained` 后，active、pending submit、pending cancel completion、ready notice、engine owned bytes 均为零。此时 64 个已取走的通知仍由调用方保留。逐个读取并销毁时，每个通知持有的 lease 在销毁前存活，随后立即释放；以后几轮的通知还能交付原来的字节。[槽位与所有权实现](../../src/experimental/io_uring/IoUringCompletionEngine.cc)

| 隔离测试进程在 drain 前的操作 | 旧合同 | 增强合同 |
| --- | --- | --- |
| 保持所有通知原位 | 退出 0 | 退出 0 |
| 交换同一槽位、来自相邻两轮的通知 | 退出 0 | 轮次字节断言失败 |
| 交换同一轮、来自不同槽位的通知 | 退出 0 | 单个 lease 释放断言失败 |

六个对照进程链接相同的原始静态库。交换发生在测试进程已取回的通知之间。生产实现通过了增强的断言。WSL2 Ubuntu 24.04、GCC 13.3、CMake 3.28.3、Ninja、Release 的登记合同通过 1/1。独立复核核对了登记用例及两种对照的真实退出原因。生产代码及默认构建图与 `6cb8338` 一致，沿用该提交的双平台回归和性能档案各自的采样基准。

```bash
cmake -S . -B ../goal-evidence/slot-retention/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_ENABLE_EXPERIMENTAL=ON
cmake --build ../goal-evidence/slot-retention/build --target gamenet_io_uring_contract
ctest --test-dir ../goal-evidence/slot-retention/build --no-tests=error --timeout 12 \
  -R '^contract\.io_engine\.test_io_uring_completion_engine$' --output-on-failure
```

登记用例的 JUnit 和编译身份存于 `../goal-evidence/slot-retention/{engine.xml,identity.sha256}`。同目录的 `controls/replay.py` 重放对照，`controls/results.json` 逐次保存源码、二进制、日志哈希和预期失败断言。

**小实验**。只交换同一轮的两份已取通知，预测字节检查和 lease 检查分别会得到什么结果。

<details><summary>定位提示</summary>

看每轮发送前的 `bytes.fill`，再看完整身份匹配以及 `receive.notice.reset()` 前后的两个弱引用断言。

</details>

<details><summary>参考答案</summary>

同轮字节相同，字节检查会通过。销毁被换入的通知释放了另一个操作的 lease，本操作的 lease 仍由被换出的通知持有，因此销毁后的 `receive.lease.expired()` 为假。跨轮交换则会先遇到字节错误。

</details>

## 冻结版本的回归

最终源码的本机运行目录为 `../goal-evidence/server/`。Release 两端确认默认清单有 133 项并运行整套 CTest；另外运行实际的 echo 客户端和五次多 worker 析构合同。Sanitizer 的三个定向用例分别为 `test_tcp_server_stop_multi_worker`、`test_tcp_server_stop_active_write` 和 `test_broadcast_tcp_multi_loop`。Windows ASan 使用 MSVC RelWithDebInfo，Linux ASan/UBSan 与 TSan 使用 Clang 18.1.3 Debug。各构建目录保留 CMakeCache、编译规则和对应二进制。

| 最终验收 | 通过 / 执行 | 原始记录（`server/` 下） |
| --- | ---: | --- |
| Windows IOCP Release 默认全量 | 133/133，71.01 s | `win-full.xml`、`win-full.log` |
| WSL2 Linux epoll Release 默认全量 | 133/133，51.88 s | `linux-full.xml`、`linux-full.log` |
| 多 worker 析构合同重复，Windows / Linux | 5/5、5/5 | `win-final-server.log`、`linux-final-server.log` |
| Windows ASan / Linux ASan+UBSan / Linux TSan | 各 3/3 | `win-asan.xml`、`asan-final.xml`、`tsan-final.xml` |
| echo 进程黑盒，Windows / Linux | 各 4/4 | `win-final-echo.log`、`linux-final-echo.log` |

全部运行已终结。验收索引 `../goal-evidence/verification.json` 保存源码 commit/tree、JUnit 与关键原件的 SHA-256；`server/index-results.py` 会逐条拒绝失败、跳过、未执行和数量不符的 case。Linux 的实际执行脚本为 `server/final-linux.sh`。检查过旧实现红、最终绿、例外回调日志、输入分片的非周期性和慢端同长度错字节对照。两处与析构有关的静态守卫、Release 断言、线程门及 Windows IOCP 里程碑守卫也已通过。

独立验收者对 `6cb8338` 的源码树和 21 份原件重新计算了哈希，逐项核对默认测试的唯一名称、实际运行数和三份 sanitizer XML，确认零跳过。另一次独立性能复算纠正了 #45 第二轮的 CPU、内核与绑核身份。至此本阶段已交接，未发现阻止审阅该分支的问题。

从已有构建目录重跑时，在工作树根目录运行：

```bash
# 默认 Release。将 linux 改成 win 即可在 Windows 的 Ninja 构建运行。
cmake --build ../goal-evidence/linux -j 4
ctest --test-dir ../goal-evidence/linux --no-tests=error --timeout 60 --output-on-failure

# Linux sanitizer。对 tsan 目录同样执行；配置时用 GAMENET_ENABLE_TSAN=ON。
cmake -S . -B ../goal-evidence/asan -G Ninja -DCMAKE_CXX_COMPILER=clang++-18 \
  -DCMAKE_BUILD_TYPE=Debug -DGAMENET_ENABLE_ASAN_UBSAN=ON
cmake --build ../goal-evidence/asan -j 2 --target gnt_contract_tcp_server_99ce850b8a \
  gnt_contract_tcp_server_08fdb50c96 gnt_integration_broadcast_9e07c4329b
ctest --test-dir ../goal-evidence/asan --no-tests=error --timeout 45 --output-on-failure \
  -R '^(contract\.tcp_server\.test_tcp_server_stop_(multi_worker|active_write)|integration\.broadcast\.test_broadcast_tcp_multi_loop)$'
```

Windows ASan 使用 x64 Developer PowerShell、`-G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGAMENET_ENABLE_ASAN_UBSAN=ON` 和同一组 target。本次交付在本地分支；尚无该分支的远端 CI 结果。正式 HP0、io_uring 持续无法提交时的停机时限，以及本阶段之外的其他负载均未获此次验收背书。

## TcpServer 析构与 worker 退役

广播用例在 Windows 上虽然返回 0，JUnit 的 system-out 仍有 `EventLoop pending functor admission is closed`。符号栈把最后一次投递定位到基准版本的 `TcpServer.cc:1842`。使用者需要观察优雅关闭结果时，应让 base 继续运行，等 `stopGracefully()` 兑现 `Drained` 后再退出。消费者验证用例已经按此合同收尾。服务器析构自有的 fallback 也需要在 base 封闭时退役 worker 上的连接。

在已有 `test_tcp_server_stop_multi_worker` 内加入独立断言。一个真实 peer 断开连接，worker 进入 down 回调；base 仍持有连接记录，先 quit，再在 owner 上销毁服务器。已断开的 worker 连接只需在其 owner 上完成最后清理。即使连接弱引用已经失效，原实现仍会报告一次 worker 回调异常。Windows 与 WSL Release 在同一个 `workerExceptions.load() == 0` 断言上失败，两份原始报告分别为 `../goal-evidence/server/win-red.xml` 和 `before.xml`。[行为断言](../../tests/contract/tcp_server/test_tcp_server_stop_multi_worker.cpp)

1. **谁持有谁。** base 拥有服务器及连接表，worker 任务持有对应连接直到 `connectDestroyed()`。每条连接必须在自己的 owner 上替换 close callback 并退役；在 base 直接销毁可能越过尚在运行的回调。
2. **撤销的时点。** `~TcpServer → lifetimeToken_.reset() → forceCloseAllConnections()`。原 worker 回投中的弱引用从这里起必然失效；当 base 已封口时，`runInLoop` 在检查那份弱引用之前就抛出异常。修复删除这个无效投递和为它设置的原子计数。
3. **跨线程边界。** 析构仍将清理投递到连接的 owner，已断开走 `connectDestroyed`，尚连接则先 `forceClose` 并在关闭回调中退役。线程池成员随后析构并 join worker。正常运行的 graceful stop 保留原有的基于代际的握手和 future。
4. **独立观测。** 回调可在断连时重入，连接计数、远端 EOF、最终引用释放、worker 回调异常和服务器 future 分别说明不同阶段。回归同时检查连接释放和异常数，广播消费者另外检查 `Drained` 和零强关。[析构实现](../../src/core/net/TcpServer.cc) · [公开关闭合同](../../include/gamenet/core/net/TcpServer.h)

**小实验**。从 `f016487` 开一个临时签出，只将 `6cb8338` 的 `tests/contract/tcp_server/test_tcp_server_stop_multi_worker.cpp` 放进去。分别在临时签出和修复分支构建这个已登记的合同。预测哪一个断言首先区分两份库。

<details><summary>定位提示</summary>

比较基准 `f016487` 和修复 `6cb8338` 的 `forceCloseAllConnections`。在测试中分别定位 base 的 `quit`、`server.reset()`、worker 的 phase 和回调异常计数。

</details>

<details><summary>参考答案</summary>

两边连接都可以释放。旧行为在最后的 worker pending functor 内向封闭的 base 投递，投递抛出的异常被 EventLoop 统计。首先区分两边的是 worker 异常计数。要求观测服务器优雅停机时，还应在 base 能继续调度的情况下等待 stop future；析构时无需等待这个 future 才能安全回收已断开的 worker 连接。

</details>

## echo_client 的红绿证据

`examples/echo_client/main.cpp` 在基准提交的 message callback 中调用 `retrieveAllAsString()`，随即将这一次读取与整条命令行消息比较并请求退出。独立对端完整接收请求并原样写回。Windows 的 12,288 B 正常回包被示例分行打印，进程返回 1；Linux 的 98,304 B 回包以 66,560 B 和 31,744 B 两段到达，进程同样返回 1。违反的是示例的字节相等约定，TCP 本身允许这样的分段。[echo 用例 intent](../../intents/usecases/echo_server.intent.md)

在 `3c22218eeb7dfc608b14fa3213ed5b36e1eb33b0`，客户端在 owner 上逐片核对请求剩余部分。最后一个匹配字节到达后只打印一次。peer 提前关闭或回复内容不同会返回 1。显式空参数沿用已接纳的零字节发送语义，在连接成功后返回 0；此例只验证连接与关闭。程序在发起连接前设置一次 5 秒总期限，之后收到部分回复不会延长它。分段夹具使用递增编号，退化成“每片从请求开头匹配”的实现也会失败。

| 实际验证 | Windows IOCP | Linux epoll（WSL2） |
| --- | --- | --- |
| 同一最终夹具运行基准程序 | segmented 返回 1 | segmented 返回 1 |
| 修复程序的 segmented / truncated / mismatch / empty | 0 / 1 / 1 / 0 | 0 / 1 / 1 / 0 |
| 独立 peer 读取到 EOF | 4/4 | 4/4 |
| 高低水恢复、跨线程 send/shutdown、TcpServer/TcpClient echo 的已有合同 | 3/3 | 3/3 |

示例黑盒只通过进程和 socket 观察行为。内部预算、IOCP 退役以及正常关闭和强制关闭的区别分别由对应的合同或单独的消费者观测给出。Windows 使用 VS 2026、MSVC 19.52.37029、CMake 4.3.1-msvc1、Ninja；WSL Ubuntu 24.04 使用 GCC 13.3、CMake 3.28.3、Ninja 1.11.1。两端均为 C++23 Release。

**重跑**。在工作树根目录运行。以下为 Linux 命令；Windows 在 x64 Developer PowerShell 中以 `../goal-evidence/win` 代替 Linux 构建目录、解释器用 `py -3`、可执行文件加 `.exe`。CI 的 Visual Studio 多配置生成器使用 `examples/Release/echo_client.exe`。

```bash
cmake -S . -B ../goal-evidence/linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build ../goal-evidence/linux --target gamenet_echo_client gamenet_echo_server \
  gnt_contract_tcp_connection_3a9321c7b2 gnt_contract_tcp_connection_0a7b4f91a3 gnt_integration_tcp_a0f86c661c
python3 tests/integration/tcp/check_echo_client.py ../goal-evidence/linux/examples/echo_client
ctest --test-dir ../goal-evidence/linux --no-tests=error --output-on-failure --timeout 30 \
  -R '^(integration\.tcp\.test_tcp_server_client_echo|contract\.tcp_connection\.test_tcp_connection_(cross_thread_shutdown|high_water_mark))$'
```

`../goal-evidence/echo/{win,linux}-baseline-confirm.log` 与 `{win,linux}-final.log` 使用相同的最终脚本。该目录还保留 configure/build 输出、合同 JUnit 和二进制 SHA-256。已执行 `tests/ci/test_workflow_jobs.py`、`tests/scope/test_intent_metadata.py` 与 `tools/check_spdx_headers.py`。工程 CI 已接入该黑盒；本地通过记录与远端 CI 各自留证。

## 自己走一遍

从公开接口看整条链路：`TcpClient::connect → Connector → TcpClient::newConnection → TcpConnection::connectEstablished → connection callback → trySend`。epoll 走 `TcpConnection::handleRead → Buffer::readFd`，IOCP 经已完成的 WSARecv 将字节交给连接。两者最终都进入示例注册的 message callback。对端先关闭时由 `finishClose → connection callback → close callback → TcpClient::removeConnection → connectDestroyed` 收尾。示例的 `client.stop()` 关闭后续连接意图，连接的 `shutdown()` 请求写半关闭。

1. 每次回调只证明当前这些字节可读。按消息而非按剩余前缀比较，合法的分段就会变成失败。
2. `remaining` 借用整个运行期内不可变的 `args.message`。`Buffer::peek()` 仅在本次消费前使用；保留它跨回调会依赖已可重用的存储。
3. owner 线程在调用 shutdown 或 forceClose 前先确定结果。关闭时连接回调可以重入，若此时仍处于等待态，一个已经匹配的请求可能被改判为失败。
4. `trySend == Accepted` 表示本地接纳；核对远端的字节需要实际读取。关闭过程是否退役干净还需要看相应的 owner 余额。示例没有引入跨线程状态，跨线程 send/shutdown 的已有合同另行运行。

**小实验**。在临时副本中运行黑盒的 truncated 场景，把对端回复从 `prefix-` 改成完整的 `prefix-suffix`，同时改变期望退出码。分别预测消息回调、断连回调会怎样影响退出码，以及哪一侧能观察到 EOF。

<details><summary>定位提示</summary>

看 [客户端](../../examples/echo_client/main.cpp) 中 `remaining.remove_prefix` 和 `finish` 的先后，再看 [TcpConnection::finishClose](../../src/core/net/TcpConnection.cc) 与 [TcpClient::removeConnection](../../src/core/net/TcpClient.cc)。

</details>

<details><summary>参考答案</summary>

短前缀只移动游标。随后 peer 半关闭，连接 down 时仍有后缀待收，进程返回 1。完整回复使客户端先进入 Matched 并输出一次，后续的断连通知不能改写结果，进程返回 0。在这两个场景中，对端都在客户端关闭后读到 EOF。这个 EOF 无法回答每一个内部 IOCP 操作何时退役。

</details>

**性能练习**。在性能记录中选择 #45 的一个计分配对，从两臂的交付帧数和 owner CPU 纳秒独立算一次 CPU/echo 变化。随后解释为何两轮可分别支持方向一致，却不能当作一台固定机器上的 24 对测量。

<details><summary>定位提示</summary>

先看对应 repeat 的 `host.json` 与 `manifest.json`，再读配对目录的 `metrics.csv` 和标为 E 的稳态记录。空闲链的取槽与还槽分别在 [Engine 实现](../../src/experimental/io_uring/IoUringCompletionEngine.cc) 的 `findFreeSlot`、`takeNextNotice`。

</details>

<details><summary>参考答案</summary>

两臂各以 CPU 纳秒除以同一计分窗口内的交付帧数，再求 `100 × (候选 / 基线 − 1)`。一个配对只给出一个差值，中位数和区间需要整组配对。#45 的两轮分别运行在 Xeon 和 EPYC 上，编译与负载身份一致仍不能替代固定主机、核绑定与频率条件。

</details>
