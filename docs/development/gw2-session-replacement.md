# GW2 玩家重连与会话换代一致性

在 `4da3cfb` 和保留的 GW0、GW1 工作区上，[独立安装包消费者](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)增加六个真实回环 TCP 用例，覆盖 [GW0 矩阵](gw0-gateway-lifecycle.md)的 GW2-01 至 GW2-03。运行方式沿用 [GW1](gw1-gateway-consumer.md)。十个进程各自建立服务、连接和执行线程，均使用公开安装目标。

## 换代时序

[协调线程](../../tests/cmake/gateway_install_consumer/main.cpp)依次连接 Alice、Bob 和第二条 Alice 连接。先让第三条连接的 JOIN 在管理线程 M 上进入等待绑定，再发送旧请求。观察到指定阶段后才允许 M 完成重绑。这样即使新旧连接共用网络线程，重绑也无需等待该线程继续读包。

[网关](../../tests/cmake/gateway_install_consumer/Gateway.cpp)在 M 上复制原绑定。重绑会修改同一个 PlayerSession 对象，保留该对象的只读指针无法还原旧代。要求会话标识相同、传输标识不同、代际严格增加、旧绑定已撤销。旧客户端进入 Closing。旧 TCP 断连回调按原传输标识执行 offline，必须返回 false，且玩家名和新传输仍指向新绑定及新端点。

M 暂存输出或广播计划时仍处理其他任务。需要暂停逻辑线程 L 或网络线程 N 时，只在测试进程内使用一次性同步点，外部协调线程直接放行，等待上限 10 秒。所有场景根据已观测状态推进。独立进程总超时 30 秒。

| 矩阵 | CTest | 换代前的证据 | 换代后的判据 |
|---|---|---|---|
| GW2-01 | `gateway.queued` | L 暂停，旧命令已接纳，队列深度 1、载荷 3 字节 | 先收到旧断连，再放开 L。请求 1 未进入处理器，`droppedStale` 增加 1 |
| GW2-02 | `gateway.handler` | L 已进入请求 1 的处理器 | 该处理器只执行一次，携原绑定返回，`droppedStale` 增加 1，旧结果未发布到 M |
| GW2-02 | `gateway.management` | M 收到结果并保留原始命令 | M 在查询旧客户端前丢弃一次，未投递网络任务 |
| GW2-02 | `gateway.owner` | 原 N 的单播回复已排队且尚未执行 | N 检查原绑定后丢弃一次，未调用 send |
| GW2-03 | `gateway.plan` | Bob 发起广播，计划已含两个不同 N 的目标，尚未调度 | M 直接报告旧目标 `OfflineSession` 一次，只有 Bob 的任务被调度并成功 |
| GW2-03 | `gateway.dispatch` | 两个目标已调度，Bob 已读到旧帧，旧 N 尚有一个任务 | 原 N 报告旧目标 `OfflineSession` 一次。该轮最终接纳 1、丢弃 1 |

检查点只能拦下仍在等待的工作。已开始的处理允许返回，绑定检查与 TCP 写入之间没有跨线程互斥保证。对端已收到的 JOIN 确认以及 Bob 收到的旧广播均单独核对。没有为旧请求重查玩家名、转投新连接或追溯撤销已交给 TCP 的字节。

## 正向对照与资源回收

每次换代后，新 Alice 收到新确认并完成 `new` 往返，Bob 完成 `healthy` 往返。两项广播用例中，旧广播仅 Bob 收到，新广播两人各收到一次。[对端](../../tests/cmake/gateway_install_consumer/Peer.h)逐字节核对长度及内容，协作关闭时继续读至 EOF，拒绝多余字节。被替换的旧连接允许重置。

每个广播目标一帧共 12 字节，测试将每个 N 限制为一个任务、12 字节，全局上限 24 字节。已排队场景在换代前后各检查一次，原 N 与全局均保留一个任务、12 字节，Bob 所在 N 的占用为零。新广播前复查进度和各级占用归零，再以相同大小验证预算可用。按目标核对调度、发送与撤销，按计划核对最终结果。正常停服要求 Drained、零强关、逻辑队列和 TCP 输出归零，连接、端点及定时器捕获全部释放。

## 本地验证

| 环境 | 独立消费者 | 额外重复 | 默认回归 | 原安装包检查 |
|---|---:|---:|---:|---:|
| Windows IOCP，MSVC 19.52 Release | 10/10 | 300/300 | 141/141 | 2/2 |
| WSL2 Ubuntu 22.04 epoll，GCC 14.3 Release | 10/10 | 300/300 | 141/141 | 2/2 |
| WSL2 Ubuntu 24.04，GCC 13.3 Debug ASan/UBSan，含泄漏检查 | 10/10 | 100/100 | 未运行 | 未运行 |
| WSL2 Ubuntu 24.04，GCC 13.3 Debug TSan | 10/10 | 100/100 | 未运行 | 未运行 |

四份新安装包关闭内部测试、性能基准和实验目标。默认套件与两项安装包检查沿用同源 GW0 构建重新执行。另用 [CI 入口](../../tools/run_gateway_consumer.py)实跑 Windows Ninja、Visual Studio 18 2026 x64 和 Linux 受限并行构建，三份报告各十项通过。Visual Studio 提示临时目录可能影响增量构建，测试每次使用新目录。

[证据校验](../../tools/verify_ci_evidence_set.py)保留 GW2 阶段双端各十项的历史归档复查。当前工作流另含 [GW3 五项过载回归](gw3-backpressure.md)和 [GW4 八项停服回归](gw4-concurrent-shutdown.md)。缺项、混用两代报告、用例被替换或未执行均由[工作流回归](../../tests/ci/test_workflow_jobs.py)覆盖。

GW2 未改库实现、公开头文件、导出目标或 API 基线。公开 API 清单校验、37 项仓库检查均通过。对照 [NS5 受审基线](../../api/baselines/v0.3.1-ns5-reviewed.json)，同一兼容线无变化，无需兼容性决策或重新评审稳定表面。

本轮验收限本地安装包和受控时序。未触发远端 CI，未覆盖 GW3 慢读与预算拒绝、GW4 并发停服或 GW5 长时间运行。HP0 保持暂停。
