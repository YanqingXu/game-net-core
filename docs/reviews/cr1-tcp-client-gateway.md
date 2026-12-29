# CR1 真实 TcpClient 游戏网关最小闭环评审

**结论**　CR1 在 Windows IOCP 与 Linux epoll 上通过本地验收。两名真实客户端在独立 C 循环上，分别在不同网络线程完成登录、心跳、编号请求、同一广播实收以及主动断开。两端均先观察零在线，再得到 Drained。独立只读复审通过。

基线是 `main` 的 `7a78d52ee41a065a4ae18b5008c6daad9fb97bec` 加未提交的 CR0 工作区。开工前按 `out/cr0/summary.json` 核对了全部 17 个文件。CR1 只扩展安装包消费者、验证脚本及相关契约文档。CR0 的 Core 修改保持原样。未提交、推送、合并或运行远端 CI。HP0 继续暂停。

[CR0 验收矩阵](../development/cr0-client-recovery.md) · [CR1 契约及测试映射](../development/cr1-tcp-client-gateway.md) · [网关使用方意图](../../intents/usecases/game_server_pipeline_demo.intent.md)

## 从请求到实收

[Client.cpp](../../tests/cmake/gateway_install_consumer/Client.cpp) 在 C 上创建两名 TcpClient。C、管理循环 M、逻辑循环 L 和实际承载两条连接的两个 N 共五个不同线程。C 在每次建立时分配本地代次和分帧器。C 的本地端口与 N 的远端端口相同。M 在登录后核对玩家与传输双索引、端点、会话和绑定代次。每次提交都记录实际载荷、本次服务端请求号与活动时刻。每个进程只启动一个网关，按 PID 和监听端口区分本次运行。

| 单进程阶段 | 客户端发送 | 客户端完整实收 | 服务端独立证据 |
|---|---:|---:|---|
| 两条连接登录 | 2 | 2 | 两组原绑定、双索引与实际连接归属 |
| 心跳 | 2 | 2 | 两个 lastActivity 从起点更新至 100 ms |
| 编号请求 | 2 | 2 | 两个序号均为 2，携带不同玩家身份，按各自绑定处理 |
| 一次双目标广播 | 1 | 2 | 两个 N 各调度并接纳一个目标，任务与字节归零 |
| 合计 | 7 | 8 | 5 次逻辑接纳、执行和输出，6 次单播和 1 次广播 |

C 按真实输入片段逐字节对比长度前缀和载荷，再由 PacketFramer 给出唯一完整帧。仅允许一个待收项，先登记期望和期限，后发送。每次实收撤销期限并验证捕获释放。出现错误、超时、超出帧边界的字节或预期外断开，进程立即失败。正常路径没有重放或自动重试。

每阶段结束先核对 C 的待收、待发、期限和分帧余量，再调用现有 `onlineBaseline(2, 0)`。广播完成与 M 收齐目标指标可能错开，等两个目标的调度和发送指标都到齐再放行。收到四帧后各自调用 tryDisconnect。客户端按原连接观察断开、GracefulShutdown 首因和内部移除，网关各观察一次 PeerEof。连接弱引用过期后才在 C 释放客户端，验证生命周期节点和回调异常为零，再回收 C。M 观察 `onlineBaseline(0, 2)` 后走 `drain({}, 2, 5, 1)`。三次停止观察共享同一结果，初始连接与强关均为零，两个 N 已退出，L 与 M 各自清理并回收。

## 独立复审与反例

同一名独立子代理先只读审查 CR0 矩阵和原 GW/OL 消费者，再复审实现与修订后的校验器。构建与试验由主工作区执行。复审最终认为可接受。

| 风险 | 复核与处置 |
|---|---|
| 把实收视为写完成，或等真实客户端保留写半边 | C 独立检查待发字节，M 单独检查连接和广播预算。主动断开后使用空活动列表排空，原生 Peer 场景保持原有断言 |
| 依赖连接分配次序 | 以实际端口、玩家和不可变绑定关联。30 轮 Release 中，alice 在 Windows 有 2 次、Linux 有 3 次对应 transport 2，均正确核对 |
| 仅核对总量会放过因果倒置 | 初版回放确实接受了先读后接入。补齐每条读记录与接入、处理的顺序，同一 owner 的请求顺序、发送与静稳点、两个广播目标实收的先后约束。允许两个 N 交错，覆盖 L 先打印处理与 M 先打印接纳两种合法顺序 |
| 重复日志凑轮次或 JUnit 汇总矛盾 | 核对 CTest 清单、可执行文件、配置、PID、逐轮日志摘要与 JUnit 原文。拒绝重复摘要，检查 errors、skipped 和 failures。每组用首轮日志构造 46 个事件反例和 5 个归档反例，全部判退 |
| 只有离线反例，未验证客户端能发现真实串号 | Linux 输出目录内单独编译变异网关，把 `ECHO bob/1/2` 的回复序号改为 9，长度不变。alice 的正常回复实收，bob 的 C 回调在原始字节比对时判退。变异代码未写入仓库源码 |

原消费者在两端均因不识别 `--cr1` 而失败。初次编译发现异常观察者需要两个参数，已依照安装头修正。首次仓库检查把独立消费者的两个文件误列为默认验证入口，导致意图统计和直接执行检查失败。已按 GW/OL 既有分类把具体独立入口放入专项测试映射，保留驱动实际执行和独立证据。默认测试清单、检查逻辑与工作流未变。

## 最终执行记录

| 检查 | Windows IOCP | Linux epoll |
|---|---:|---:|
| 默认 Release CTest | 141/141 | 141/141 |
| Release 独立安装检查、GW 场景 | 2/2，23/23 | 2/2，23/23 |
| Release 独立 CR1 进程 | 30/30 | 30/30 |
| Debug 独立安装检查、GW 场景 | 2/2，23/23 | 2/2，23/23 |
| Debug 独立 CR1 进程 | 5/5 | 5/5 |
| OL1 三秒短测窗口数 | 12 | 10 |
| OL2 两轮临时生命周期、换代、迟到 | 8、4、4 | 8、4、4 |
| OL3 阶段数和临时连接数 | 5、16 | 5、16 |
| OL1、OL2、OL3 无效样本判退 | 22、34、43 | 22、34、43 |
| OL4 与 OL4.1 离线对照 | 通过 | 通过 |

Windows 使用 MSVC 19.52.37032、CMake 4.3.1。Linux 使用本机 WSL2 Ubuntu 22.04、GCC 14.3、CMake 3.28.3。默认套件复用 CR0 的构建目录，增量构建后重新运行。消费者均使用新构建的测试关闭安装包。常规验证由驱动复制消费者源文件到临时目录，限制到指定的 GameNetCore 配置文件。CR1 使用 GW 清单中的同一个可执行文件，独立生成日志、JUnit 与核对结果。Release 与三个 OL 短测的二进制摘要一致。

另在 WSL2 Ubuntu 24.04、GCC 13.3 分别构建 ASan/UBSan 和 TSan 的 Debug 安装包及消费者，均采用 `-fno-pie`、`-no-pie`。CR1 各 10/10 通过，ASan 开启泄漏检测。仓库 40/40 项检查通过。与 NS5 同线快照比较，34 个稳定头指纹、头文件和目标清单均未变化。历史和同线比较与 CR0 归档一致。没有验证跨版本 ABI。

## 复跑与本地证据

对每端分别选择新的构建及证据目录。以下命令在具备 C++23 工具链、CMake、Ninja 和 Python 的环境执行。Windows 使用 VS 开发环境，将 `python3` 换为 `py -3`。

```sh
cmake -S . -B producer -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build producer --parallel 4
cmake --install producer --prefix "$PWD/prefix"
python3 -B tools/run_gateway_consumer.py --prefix "$PWD/prefix" --evidence-dir "$PWD/gateway" --generator Ninja --client-rounds 30
python3 -B tests/ci/test_gateway_client.py "$PWD/gateway/client"
```

Debug 另建目录，配置和驱动同时选择 Debug，驱动传入 `--config Debug --client-rounds 5`。原驱动默认运行一次 CR1，未额外注册第 24 个 GW 用例。

本地 `out/cr1/` 保存 `summary.json`、`review.html` 和逐次输出。常规目录为 `win/`、`linux/`、`win-debug/`、`linux-debug/`。入口分别为 `consumer.xml`、`gateway/junit.xml`、`gateway/client/junit.xml` 和 `gateway/client/verified.json`。原始日志与独立 CR1 报告同目录。消毒器结果在 `ASAN_UBSAN/client/` 和 `TSAN/client/`。单独变异结果见 `linux/mutation/wrong-reply.log`。这些临时产物不进入版本库。

## 阶段边界

本轮仅证明正常路径。客户端序号按各自连接生成，单进程只有一个网关实例和两条初代连接。未模拟跨实例复用及旧代迟到，未进行小时级耐久或性能测量。下一阶段 CR2 可保留在线玩家为对照，在明确的失败后分别验证自动与显式重连、重新绑定和实收。CR2 尚未启动。
