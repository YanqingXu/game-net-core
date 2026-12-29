# CR0 客户端断线恢复与会话一致性评审

**结论**　CR0 本地验收通过。已修复跨线程清理丢失、退出时重复接纳、定时器残留和 IOCP 取消后迟发失败。传输层可进入 CR1。客户端登录、请求和网关恢复的端到端证据仍需从 CR1 开始建立。

基线为 `main` 的 `7a78d52ee41a065a4ae18b5008c6daad9fb97bec`。启动时工作区干净，与本地 `origin/main` 相同。对照 `out/ol6-close/package/OL6-closeout.md` 及 OL6 主线归档。以下结论覆盖该基线上的本地工作区，未提交、推送、合并或执行远端 CI。HP0 暂停。

[专项契约与 CR0–CR6 验收矩阵](../development/cr0-client-recovery.md) · [客户端意图](../../intents/modules/tcp_client.intent.md) · [连接器意图](../../intents/modules/connector.intent.md) · [网关使用方](../../intents/usecases/game_server_pipeline_demo.intent.md)

## 独立复审与处置

一名独立子代理只读检查了基线和修订后的生命周期。覆盖 TcpClient、控制句柄、Connector、TcpConnection、网关的网络线程、管理线程、逻辑线程以及 SessionManager。复审提出的 IOCP 分歧单独做了 Windows 反例。下列位置按最终工作区标识，反例与执行结果由主工作区验证。

| 编号 | 复现顺序与影响 | 处置和证据 |
|---|---|---|
| CR0-01 高，已修复 | 对端保持写半边，跨线程 Control 接纳 disconnect，随后 quit。原先 owner 再调公开入口会被拒。若封口后再投 connect 被拒，还可能清空先前操作。两条路径都丢失优雅关闭首因 | [TcpClient.cc](../../src/core/net/TcpClient.cc) 第 44–65、120–137、488–534 行。锁内信号接纳才替换邮箱。原生命周期节点在 owner 解锁后直接处理已接纳清理。单纯的退出通知不覆盖已排队的直接 disconnect。对照 stop 保持活动连接 |
| CR0-02 高，已修复 | 排队或在途的 connect 在 quit 后仍可能合并为 Accepted。退出期间的未启动任务可能继续建连 | 同文件第 191–213、541–581、689–697 行。先验执行器准入，再合并。退出节点停止 Connector，任务和 fd 交接核对循环阶段。断言重复请求返回 Shutdown、无新连接或终端失败、清理后节点及完成计数归零 |
| CR0-03 高，已修复 | 新 start 覆盖旧退避票，或 quit 后公开 cancel 遭拒。强捕获可保活对象。只改弱捕获仍可能遗留定时器和控制块 | [Connector.cc](../../src/core/net/Connector.cc) 第 32–38、145–175、231–249、354–393、594–628 行。复用 [owner 定时器退役](../../src/core/net/EventLoop.cc) 能力。超时注册失败由局部 Socket 回收。退避弱捕获，换代先退旧票。长截止期前分别检查对象与控制块释放 |
| CR0-04 高，已修复 | 首次轮询前触发已注册超时，在观察者内 quit。Windows 的 ConnectEx 取消完成仍发 TerminalFailure。相同顺序下 epoll 已抑制该通知 | [Connector.cc](../../src/core/net/Connector.cc) 第 344–350、660–696 行。先清理旧 Channel、套接字和取消保护，再检查 Running。继续运行的对照组恰有一次失败，退出组为零。Windows 的 retained、outstanding 各从 1 回到 0 |
| CR0-05 兼容性，已修正 | 第一版把 RetryScheduled 移到定时器注册之后。观察者内禁用重试仍触发第二次尝试，双端反例失败 | 同文件第 605–624 行。恢复原观察顺序，回调返回后复核代次、连接意图、重试开关和循环阶段。观察者内禁用只有一次尝试，注册后禁用仍完成已安排的第二次尝试。原版 Linux 库通过相同对照 |

## 哪些边界已验证

- [控制生命周期](../../tests/contract/tcp_client/test_tcp_client_control_lifetime.cpp)区分普通队列和预留容量耗尽、邮箱合并、已接纳的清理与拒绝覆盖。保留句柄不延长客户端寿命。客户端析构后返回 OwnerUnavailable。测试在观察首因后才强关，让仍打开的对端不会掩盖丢失的 disconnect。
- [退避与停止](../../tests/contract/connector/test_connector_retry_stop.cpp)使用绑定但未监听的回环端口。通过已有私有测试工具推进真实定时器，隔开超时、通知与首次轮询。在一小时退避期间重入 stop、下一轮 start、quit 后 stop、释放最后所有者。独立安装消费者不依赖该工具。
- [自动与显式换连](../../tests/contract/tcp_client/test_tcp_client_close_reason.cpp)用真实 TcpClient 和 Acceptor 分别实收 A、B。首条连接收到 PeerEof。自动路径在一小时退避期限前恢复。显式路径在首因回调内连续两次请求并禁用自动重试。两条路径均恰好建立两次，旧对象发送返回 Closed，强关返回 Shutdown，新连接以 GracefulShutdown 收尾。
- [网关换代](../../tests/cmake/gateway_install_consumer/Gateway.cpp)和 [OL2 逆序离线](../../tests/cmake/gateway_install_consumer/Churn.cpp)在原 23 项场景和在线短测内增加断言。用新绑定活动时刻加一秒投递旧心跳，要求拒绝。再处理旧离线，验证当前活动时刻、玩家与传输双索引、端点、绑定和后续收发。

## 线程、所有权和请求终态

1. 客户端循环 C 独占 TcpClient、Connector、TcpConnection 的网络状态。外线程持有效对象时可用 typed facade，也可保留不拥有客户端的 Control。需要确定顺序的调用走同一入口。准入锁先于连接锁，执行网络操作和用户回调时释放锁。
2. 连接成功回调入口移交 fd，接收方立即用 Socket 托管。旧连接先解除注册才可重启。IOCP 取消后仍消费完成包。退出通知只撤销建连与重试。活动连接需在 C 退出前明确断开、排空或按期限强关。
3. [TcpConnection::finishClose](../../src/core/net/TcpConnection.cc) 第 903–958 行依次通知断开、首因、内部移除。建立、消息、失败和关闭观察者均可能重入。第 1103–1123 行复制的写完成通知可以迟到。跨轮用原代次及弱目标复核，不能把通知当作实收。
4. [TcpClient::removeConnection](../../src/core/net/TcpClient.cc) 第 818–856 行先选择仍有效的显式替换，其次选择自动重启。失败尝试才进入退避。内部请求号可能跨越多次成功连接，使用方按每次建立分配新代次，重新登录，按原身份结算在途请求。
5. [SessionManager](../../src/game_session/SessionManager.cc) 第 78–163 行区分 Created、Existing、Rebound 和拒绝。旧离线与心跳只查 transport。[未跟踪绑定](../../src/game_session/PlayerSession.cc)也可能通过 isCurrent。M 必须保留原绑定值并验证跟踪状态、代次与实例。N、L 和客户端各自在投递点复查权限。失联时服务端执行结果可能未知，禁止隐式重放。

## 本地证据

| 最终检查 | Windows IOCP | Linux epoll |
|---|---:|---:|
| Release 默认 CTest | 141/141 | 141/141 |
| 稳定及预览目标独立安装检查 | 2/2 | 2/2 |
| GW 独立安装消费者 | 23/23 | 23/23 |
| 三项定向测试各 30 轮，逐轮校验名单及终态 | 90/90 | 90/90 |
| OL1 三秒短测窗口数 | 12 | 10 |
| OL2 两轮的临时生命周期、换代、迟到记录 | 8、4、4 | 8、4、4 |
| OL3 一轮的阶段数、临时连接数 | 5、16 | 5、16 |
| OL1、OL2、OL3 无效样本判退 | 22、34、43 | 22、34、43 |
| OL4、OL4.1 离线对照 | 通过 | 通过 |

两端使用 C++23、Ninja。Windows 使用 MSVC 19.52.37032，Linux 为本机 WSL2 Ubuntu 22.04、GCC 14.3。另在 WSL2 Ubuntu 24.04、GCC 13.3 Debug 分别启用 ASan/UBSan 和 TSan，使用 `-fno-pie`、`-no-pie`。各运行三项回归十轮，各 30/30 通过，ASan 开启泄漏检测。此处未重跑 OL 小时级耐久或原生 Linux 性能测试。

同一条 0.3 兼容线以 [NS5 快照](../../api/baselines/v0.3.1-ns5-reviewed.json) 为准，标签指向 `ee0368e6ac8e7693740d864b9ab2d4cd2d8d065f`。34 个稳定头指纹未变。头和目标无增删、分类变动，无新增兼容性决策。0.2 历史比较仍含既有差异。两份 JSON 均与 OL6 主线归档逐项一致。未改安装头、清单或导出目标。本轮只复核源码和消费行为，未验证跨版本二进制 ABI。

沿用 OL6 的 38 项脚本，另加公共清单和 TimerQueue 检查，共 40/40。首次运行的 endurance 与 intent 两个脚本未找到 MSVC，切换 VS 开发环境并指定 Ninja 后全量重跑通过。

### 证据定位与复跑

本地 `out/cr0/` 不进入版本库。各端目录为 `win/`、`linux/`。对照使用同一套测试名，反例按当次源码行号保留。

- 原库的 `win/baseline.xml` 与 `linux/red.xml` 各有两项失败，分别为定时器保活和优雅关闭首因丢失。Linux 临时拆分探针 `linux/probe-baseline.log` 在 11 条路径中检出 8 条失败。
- 两端 `decision-before.xml` 记录观察顺序回归。`win/cancel-before.xml` 和 `linux/cancel-before.xml` 记录 IOCP 分歧。仅移除 start 退役旧票的一行后，`linux/probes/without-retire.log` 命中控制块计数断言。探针仅在输出目录构建。
- 最终证据为各端 `final.xml`、`consumer.xml`、`final-gateway/junit.xml`、`final-gateway-run.log` 与 `repeat/01.xml` 至 `30.xml`。消毒器逐次记录见 `ASAN_UBSAN/console.log`、`TSAN/console.log`。脚本和 API 结果见 `verified-guards/`。

以下在各自工具链环境执行，构建目录和网关证据目录每端独立。网关驱动要求新的证据目录。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=ON -DGAMENET_BUILD_BENCHMARKS=OFF -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build build
ctest --test-dir build -C Release --timeout 90 --no-tests=error --output-on-failure
ctest --test-dir build -C Release -R '^contract[.](connector[.]test_connector_retry_stop|tcp_client[.]test_tcp_client_(control_lifetime|close_reason))$' --repeat until-fail:30 --timeout 30 --no-tests=error --output-on-failure
cmake -S . -B producer -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build producer
cmake --install producer --prefix "$PWD/prefix"
cmake -S tests/cmake/install_consumer -B consumer -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PWD/prefix"
cmake --build consumer
ctest --test-dir consumer -C Release --no-tests=error --output-on-failure
python3 -B tools/run_gateway_consumer.py --prefix "$PWD/prefix" --evidence-dir "$PWD/gateway-evidence" --generator Ninja
python3 -B tools/compare_public_api_manifest.py --compatibility-baseline api/baselines/v0.3.1-ns5-reviewed.json --fail-on-compatibility-decision --fail-on-stable-surface-review
```

## CR1 建议

继续使用 [Scenario](../../tests/cmake/gateway_install_consumer/Scenario.h) 的 M、L 和两个 N。保留原生 Peer 用于半关闭和错误注入，另在独立 C 上让两名真实客户端完成 JOIN、心跳、带代次与序号的回显以及一次广播。现有 JOINED 仅含玩家名，网关 requestId 由 M 分配。用本连接实收与 M 侧原绑定记录互证。不要把核心请求号写入协议。

首个闭环先让客户端主动退出，等待 `onlineBaseline(0, retired)`，再走空活动列表的 `drain`。现有 Peer 收到 FIN 后仍能保留写半边，真实客户端不能照搬这项等待断言。后续同账号接管先撤销旧客户端的恢复权限。并发场景按真实 transport 匹配，避免假定两个 N 的通知顺序。CR1–CR6 均未执行。
