# CR5 网关重启与并发退出

沿用 [CR0 矩阵](cr0-client-recovery.md) 和 [CR4 安装包消费者](cr4-reconnect-isolation.md)。新增独立进程 `--cr5`，保留原 23 项 GW 清单。应用层负责恢复授权和实例号。网络库只提供公开连接、控制、循环及停服能力。

## 执行前冻结

- 每进程 G1、G2 各一个 M、一个 L、两个 N，依次在同一 IPv4 回环地址启动，禁用 reusePort。G1 接纳四条连接，认证三条，G2 接纳和认证一条。禁用已建立客户端的自动重试。单连接待发和输入上限各 1 KiB，每客户端最多一项等待。M 最多暂存两条结果和一条待绑定。L 每 2 毫秒最多两项。
- 客户端等待、单项观察及服务端排空期限各 5 秒，停服结果最多等待 7 秒，测试门和绑定期限各 10 秒，认证 15 秒，进程 30 秒。空窗期只有两个连接请求，退避固定 500 毫秒。G2 至少运行 550 毫秒后再检验新往返。
- 仅协调者跨循环等结果和 join。C 持有 alice、bob 跨越重启。X 持有 work、pending，Y 持有空窗期两个探针。X、Y 用独立线程栈上的 EventLoop，退出后在原线程检查清理并销毁客户端。测试门不持网关锁，协调者直接放行。每个控制句柄在退出前外线程重复 stop，owner 重复 quit，封口后验证 Shutdown，销毁后验证 OwnerUnavailable。接纳可以合并，不能据此推算执行次数。stop 不负责关闭已建立 TCP。
- 保留旧实例的共享停服结果和只含值的业务结果副本，不保留旧连接、端点或会话。分别核对登录、业务请求、TCP、退避、停服观察者和 owner 的终态。X 在封口后主动强关自己的两条 TCP，单独验证 G1 无超时强关。Y 的第二个连接在封口后可以记录一次原生错误，须早于退休，且不得触发应用回调。
- 应用期限撤销用弱引用验证。X、Y 观察 TimersDrained，记录未触发定时回调。Connector 票据和 IOCP 操作分别用底层退休契约检验，不将消费者的回调数等同于内核在途计数。

## 阶段契约

| 阶段 | 必须观察 |
|---|---|
| CR5-01 旧服在线 | alice、bob、work 实收登录。alice、work 各有一条经 L 返回 M 的真实在途结果。pending 的 JOIN 已进入 M 并持有绑定期限。X 保持在处理回调内 |
| CR5-02 停服交叠 | 两名 X 客户端经外线程重复停止。G1 封口、撤销两条结果和待绑定，拒绝迟到绑定，撤销双索引。重复零期限停服仍未就绪。C 收到 FIN，alice 只终结一次旧请求。X 在运行期撤销两个业务期限，再交叠 owner 退出和连接回收。G1 三次观察同一 Drained，初始四条、服务端强关零条 |
| CR5-03 无监听空窗 | G1 的 M、L 和两 N 均退出。Y 对原地址发生真实失败并进入退避，另一个请求在 owner 的同一轮发起、尚未分发连接结果。重复停止和退出。不得发布连接、终态失败或触发定时器。核对 owner 清空队列、生命周期节点和异常 |
| CR5-04 同址换代 | 旧授权及 bob 的恢复被拒绝，只有 alice 持新授权显式连接。新旧实例的玩家、session、transport、generation、request 与结果字节相同。旧心跳、离线和结果均须经过实例判定，新活动时间、双索引和待收保持不变。只消费新结果一次，跨过原退避后再完成 PING |
| CR5-05 新服收尾 | 主动断开并核对 C 回收，G2 单独排空。两次停服共享状态相互独立，旧结果仍可读。连接、端点、计时器、输出、队列及会话归零 |

## 验收

[场景](../../tests/cmake/gateway_install_consumer/Restart.cpp)、[网关](../../tests/cmake/gateway_install_consumer/RestartGateway.cpp)、[驱动](../../tools/run_gateway_consumer.py)、[回放](../../tools/verify_gateway_restart.py)和[反例](../../tests/ci/test_gateway_restart.py)。Windows IOCP、Linux epoll 各 Release 30、Debug 5 个进程，Linux ASan/UBSan 含泄漏检查及 TSan 各 10 个。双端重跑默认套件、安装包、GW、OL 短测和 CR1–CR4，复核稳定 API。结果见[评审](../reviews/cr5-gateway-restart.md)。
