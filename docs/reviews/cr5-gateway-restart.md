# CR5 网关重启与并发退出评审

依据 [CR0 验收矩阵](../development/cr0-client-recovery.md)和 [CR5 退出契约](../development/cr5-gateway-restart.md)。本地 main 和 origin/main 指向 `7a78d52e`，开始前逐项核对 CR4 归档的 47 个工作区文件。沿用 [GW/OL 独立 CMake 安装包消费者](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)，保留 23 项 GW 清单。CR5 只改消费者、验收工具及契约记录，核心实现、安装头、导出目标和工作流没有新增变化。

**本地双端验收和独立只读复核通过。** 90 个进程各执行一次同址重启。每次均只允许 alice 恢复，旧实例的同号结果、心跳与离线均被拦截。新会话各实收一条 ECHO 和一条 PING 回复。新旧两个网关各自得到 Drained，共 180 次，服务端强关为零。

## 生命周期核对

[场景驱动](../../tests/cmake/gateway_install_consumer/Restart.cpp)在同一进程中依次构造两个网关，绑定相同 IPv4 回环地址和端口，关闭 reusePort。每个网关都有新的管理循环 M、逻辑循环 L 和两名网络工作线程 N。协调者只在循环外等待。跨代客户端 alice、bob 留在 C 中。X、Y 各有两个客户端，在 owner 栈上的循环返回后由原线程销毁。应用授权、请求跟踪和实例判断均留在消费者。

| 阶段 | 运行时约束 | 90 个进程合计 |
|---|---|---|
| CR5-01 原网关 | alice、bob、work 各实收 JOINED。pending 已进入待绑定并持有计时捕获。alice 和 work 的 ECHO 经 L 返回到 M 后暂存 | 接入 360 条，绑定 270 条，保留 180 条真实业务结果 |
| CR5-02 停服并退出 | 在 X 尚未放行时重复外线程 stop，旧服撤销两条业务结果、一个绑定并拒绝迟到认证。第二个零期限停服观察仍未就绪。C 等到 FIN，X 撤销两个等待后重复 quit，再由 X 主动回收已建立连接 | C 收到 180 次 PeerEof，alice 有 90 项断线终态。X 取消 90 项业务等待和 90 项登录等待，客户端主动 ForcedShutdown 180 次。旧服初始四条，90 次排空 |
| CR5-03 无监听空窗 | G1 的两个 N、L、M 均已退出。Y 对原端口真实发起连接，首次失败后在 500 毫秒退避内再发起另一条连接。第二次尚未分发结果时重复停止和退出 | 90 次退避，停止观察落在失败诊断后 1–30 毫秒。未发布连接、业务失败或定时回调 |
| CR5-04 新网关 | 只允许 alice 以新授权显式重连。两次 ECHO 都用 `alice/1`，session、transport、generation、request 全为 1，恢复客户端的本地连接代次升到 2 | 拒绝 90 次旧授权和 90 次 bob 恢复。旧心跳、离线和回复各拦截 90 次。新结果只消费一次，跨过原退避窗口后再实收 PING |
| CR5-05 收尾 | G2 单连接主动退出，两个网络工作线程均已结束。三名观察者共享每个网关各自的结果，旧结果在新网关销毁后仍可读取 | 新代 GracefulShutdown 90 次。新服初始零条，90 次排空。最终队列、输出、连接、端点、会话和应用计时捕获均释放 |

[网关实现](../../tests/cmake/gateway_install_consumer/RestartGateway.cpp)仅把旧结果复制为值。G2 到达同号在途点后，先确认修改实例号即可使两个结果逐字段相等，再将逻辑时间推进 100 毫秒。旧事件进入与新回复共用的检查，核对双索引仍指向同一个当前会话、活动时间未变、待发槽未消耗。客户端按真实长度头和字节核验回复。新网关至少运行 550 毫秒后再发心跳。两端不假定线程编号跨实例唯一。

X 对应业务在途和绑定中，Y 对应退避和连接中。每个 owner 暂停时，两份 TcpClientControl 各收到两次外线程 stop。owner 两次 quit 之后，外线程再次尝试 connect 和 stop 都得到 Shutdown。线程退出后相同操作都得到 OwnerUnavailable。合计 720 次接纳、720 次封口拒绝、720 次对象失效拒绝。控制请求允许合并。停掉重试意图不会关闭已建立 TCP，所以 X 在封口后显式执行两次客户端强关。G1 记录的四个服务端首因均为 GracefulShutdown。

## 双端实测

| 环境 | Release | Debug | 默认套件 | 独立安装和 GW |
|---|---:|---:|---:|---|
| Windows IOCP，MSVC 19.52 | 30/30 | 5/5 | 141/141 | 两配置分别 2/2、23/23 |
| WSL2 Ubuntu 22.04 epoll，GCC 14.3 | 30/30 | 5/5 | 141/141 | 两配置分别 2/2、23/23 |
| WSL2 Ubuntu 24.04 epoll，GCC 13.3 | — | ASan/UBSan 含泄漏检查 10/10，TSan 10/10 | — | 分别安装带消毒器的库并构建消费者 |

- 两个普通平台均用独立前缀、Ninja 和 C++23。正式网关驱动将消费者复制到临时目录，以安装包配置构建。每种配置的 GW、CR1–CR5 共用同一可执行文件。每端 Release 重跑 CR1、CR3 各 30 次，Debug 各 5 次，各配置另跑 CR2、CR4 各 1 次。每端 Release 完成 OL 在线 3 秒、轮换 2 轮、压力 5 阶段及原反例。
- [Connector 计时退休](../../tests/contract/connector/test_connector_retry_stop.cpp)与 [TcpClientControl 生命周期](../../tests/contract/tcp_client/test_tcp_client_control_lifetime.cpp)两端各追加 10 次。Windows 另对 [IOCP 关闭](../../tests/integration/tcp/test_iocp_quit_completion_drain.cpp)和[接入与连接完成包](../../tests/integration/tcp/test_iocp_accept_connect_quit_completion_drain.cpp)各追加 10 次，全部通过。消费者观察无定时回调、循环进入 Shutdown、控制和生命周期队列清空。内部计时持有和完成包余额由这些核心契约另验，消费者未读取私有计数。
- 40 项仓库检查通过，54 个有效 intent 目标和 290 条显式验证路径保持有效。相对 NS5 基线的 34 个稳定头指纹无变化，同线与历史 API 报告均与 OL6 收口记录一致。
- Windows 的 35 份日志各有一次原生失败诊断。Linux 的 55 份各有两次。第二次发生在 Y 封口后、owner 退休前，已就绪的错误可以先于生命周期节点被分发。回放同时检查原始错误流、同一原生线程及时间下界。底层诊断不计入应用终态。

## 反例和独立复审

原 CR4 程序在两端均拒绝未知选项 `--cr5`。新驱动拒绝零轮次。Linux 安装包的两个隔离消费者副本分别去掉实例判断和玩家授权判断。前者在旧心跳误入新会话时失败，后者在尝试为 bob 启动新连接时被状态机拦截。两次均在对应断言处退出，未改生产源码。

独立只读复审覆盖设计、实现、证据回放及最终复检。按初审意见补齐服务端和探针的 1 KiB 限制，用耗时证明外线程停止处于退避内，明确区分定时回调和底层票据。初版每组拒绝 93 个事件反例。复审另找出五个能被接受的错误顺序，两个平台均复现，已加入[反例集](../../tests/ci/test_gateway_restart.py)。

- 首帧读取必须晚于客户端上线和服务端接入。
- 同一 N 在该连接上必须先完成上一笔发送才能读取下一请求。新实例的时钟推进必须晚于本次 ECHO 发出和输出。
- 同一 C 或 X 上的两组断开和关闭原因回调不能交叉。允许不同线程交错、接收记录先于发送接纳记录和任意 TCP 分片。

修正[回放器](../../tools/verify_gateway_restart.py)后，六组 90 份原始记录全部通过。每组首份轨迹均拒绝 **98 个事件反例及 10 个归档反例**。独立只读终审确认五处漏判闭环，无剩余阻断。

## 复现和证据

在新的构建、安装和证据目录中执行。Windows 使用 VS 开发环境，将 `python3` 换为 `py -3`。

```sh
cmake -S . -B producer -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build producer --parallel 4
cmake --install producer --prefix "$PWD/prefix"
python3 -B tools/run_gateway_consumer.py --prefix "$PWD/prefix" --evidence-dir "$PWD/gateway" --generator Ninja --client-rounds 30 --recovery-rounds 1 --session-rounds 30 --burst-rounds 1 --restart-rounds 30
python3 -B tests/ci/test_gateway_restart.py "$PWD/gateway/restart"
```

Debug 将生产者改为 Debug，驱动使用 `--config Debug --client-rounds 5 --recovery-rounds 1 --session-rounds 5 --burst-rounds 1 --restart-rounds 5`。五个轮次选项默认各 1，每个 CR5 进程上限 30 秒。

本机 `out/cr5/` 保留 `summary.json`、离线 `review.html`、`before-controls.log`、`verified-guards/` 和 `linux/mutation/`。普通构建证据在 `{win,linux,win-debug,linux-debug}/gateway/restart/`，消毒器在 `{ASAN_UBSAN,TSAN}/checked/`。每组有原始日志、错误流、JUnit、清单、摘要和组目录下的 `replay-final.log`。默认和专项追加结果见两端的 `default.xml`、`focus.xml` 和 `focus.log`。

本轮覆盖单进程内两个独立网关实例的有序重启。进程崩溃、跨主机故障转移和长期耐久未验证。下一阶段建议按 CR0 矩阵另行冻结耐久负载和资源阈值。CR6、HP0 均未启动，未推送、合并或触发远端 CI。
