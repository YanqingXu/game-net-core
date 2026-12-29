# CR3 会话换代与迟到消息隔离评审

**本地验收通过。** 按 [CR0 矩阵](../development/cr0-client-recovery.md)和 [CR3 契约](../development/cr3-session-isolation.md)运行 90 个独立进程。990 个 alice 业务请求中，270 个由当前回复结算，630 个因换代撤销，90 个因离线撤销。810 个迟到的应用事件全部被拒绝。每轮三个复用序号的请求都收到正确回复，bob 持续在线。90 次排空均为 Drained，无强关。

基线为 main `7a78d52e` 加未提交的 CR0–CR2。开始前核对 CR2 归档的 35 个工作区文件指纹。CR3 沿用[独立安装包消费者](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)，只在使用方实现恢复策略。核心实现、安装头、协议、导出目标和工作流均未变动。

## 身份与终态

[场景](../../tests/cmake/gateway_install_consumer/Sessions.cpp)让四个真实 TcpClient 共用客户端循环。网关有一个管理循环 M、一个逻辑循环 L 和两个网络循环 N。bob 始终占用首条连接。A、B、C 为 alice 的三个独立客户端。R 和 D 都由客户端 C 发起。表中编号来自单个新进程的依次登录。

| 登录 | 认证结果 | 服务端 session / transport / 绑定代次 | 客户端实例 / 连接代次 / 本地登录号 |
|---|---|---|---|
| bob | Created | 1 / 1 / 1 | bob / 1 / 1 |
| A | Created | 2 / 2 / 2 | A / 1 / 1 |
| B | Rebound | 2 / 3 / 3 | B / 1 / 1 |
| C | Rebound | 2 / 4 / 4 | C / 1 / 1 |
| R | Existing | 2 / 4 / 5 | C / 1 / 2 |
| D | Created | 3 / 5 / 6 | C / 2 / 1 |

[客户端](../../tests/cmake/gateway_install_consumer/Client.h)在旧实例失去恢复权限后仍等待真实断开。A、B 先停止重连意图，原连接保持到网关换绑关闭。C 刷新时沿用同一端点和连接。随后主动下线，确认对应会话释放，再显式重连。[请求表](../../tests/cmake/gateway_install_consumer/SessionInbox.h)用实例、连接代次、登录号、序号核对来源。解码和到期事件携带原身份，角色字母只供场景调度及核对载荷。旧结果交付时会逐次检查当前槽及其计时捕获仍有效。

| 路径 | 实测顺序与判据 |
|---|---|
| CR3-01 连续顶替 | A 的第 2 个输出扣在 M。B 的第 2 个请求进入 L 处理器，第 3 个进入队列。C 顶替后放行。处理器返回时原绑定失效，队列项未执行，M 拒绝旧输出。15 个接纳项对应 14 次处理、2 个逻辑丢弃和 13 个输出 |
| CR3-02 逆序交付 | C 的 1 号请求尚未结算时，按 B、A 顺序处理旧离线和心跳，核对双索引和活动时间不变。随后分别交付 B、A 的真实到期事件与已解码回复，最后结算 C |
| CR3-03 原端点刷新 | 重复 JOIN 已到 M，旧单播和广播留在暂停的 N。bob 先实收旧广播。600 毫秒刷新后，旧 N 单播丢弃，旧广播的 alice 目标为 OfflineSession，新广播两人均实收。M 同一轮按原绑定拒绝旧心跳与离线。C 的 2 号超时和回复均不能影响 R 的 2 号 |
| CR3-04 下线重登 | R 首条应用命令前先检查 1001 毫秒的旧空闲期限。R 主动下线并释放后，D 复用 3 号。依次拒绝 R 的超时和回复、C 的超时。最后一项仅连接代次不同。bob 在刷新及重登后两次心跳均成功 |
| CR3-05 清算 | 每轮 21 次客户端发送、18 帧实收。6 次登录确认和 9 个业务单播，加 3 个广播实收。11 个 alice 业务请求各有且仅有一次终态。5 个旧定时器实际触发，7 个回复完成解码。12 个事件捕获全部释放。在线数、待处理、发送预算、计时捕获、生命周期节点及异常计数回零，3 个停止观察者共享结果，两个网络线程退出 |

## 独立只读复审与反证

子代理独立复审契约、C++ 实现和回放校验，在修订后复核通过。构建、运行、变异及证据归档由主工作区完成。

- 初版将顶替关闭原因判断放在建连失败回调，导致 A、B 被误记为主动关闭。改为在关闭首因回调读取并检查真实 reason 和 nativeError。正式样本共 180 次 PeerEof、270 次 GracefulShutdown。保留 Reset 的合法分支，使用独立的原始错误流核对实例和错误码。CR3 的 Reset 诊断仅经构造样本验证。
- 广播全局预算归还、进度计数更新及 M 收到成功指标有先后差异。[网关](../../tests/cmake/gateway_install_consumer/Gateway.cpp)等三者一致后再做刷新前后两次预留核对。旧期限检查提前到 R 的首次心跳之前。
- 原回放放过等长末片晚于绑定、同一客户端接收回调内插入到期事件、新 JOIN 发送记录晚于旧断开三种错误。现按实际行号核对分片区间和客户端顺序。允许合法单字节分片、跨线程交错和原生非 UTF-8 诊断。每组首轮均拒绝 84 个事件及诊断反例、10 个归档反例。见[回放器](../../tools/verify_gateway_sessions.py)与[反例](../../tests/ci/test_gateway_sessions.py)。
- 原 CR2 消费者在两端均拒绝未知选项 `--cr3`。另在 Linux 输出目录单独编译三份变异版本，分别在匹配时忽略实例、登录号、连接代次。它们依次在 C1、R2、D3 把旧超时交给当前请求，触发断言。三个变异均未进入项目源码。

## 双端验证

| 检查 | Windows IOCP | WSL2 Linux epoll |
|---|---:|---:|
| Release 默认 CTest | 141/141 | 141/141 |
| Release 安装消费者、原 GW | 2/2，23/23 | 2/2，23/23 |
| Release CR1、CR2、CR3 独立进程 | 30/30，1/1，30/30 | 30/30，1/1，30/30 |
| Debug 安装消费者、原 GW | 2/2，23/23 | 2/2，23/23 |
| Debug CR1、CR2、CR3 独立进程 | 5/5，1/1，5/5 | 5/5，1/1，5/5 |
| OL1 三秒窗口数 | 12 | 10 |
| OL2 两轮生命周期、顶替、迟到 | 8、4、4 | 8、4、4 |
| OL3 阶段、临时连接 | 5、16 | 5、16 |
| OL1、OL2、OL3 反例 | 22、34、43 | 22、34、43 |
| OL4、OL4.1 离线检查 | 通过 | 通过 |

Windows 使用 MSVC 19.52.37032，WSL2 Ubuntu 22.04 使用 GCC 14.3。增量确认 CR0 默认构建后重跑全套。独立消费者使用新构建且关闭测试、基准和实验模块的安装包。每组核对 GW 的原清单、CR1–CR3 及 Release 的 OL 短测二进制摘要。CR2 本轮只跑兼容性短测。另在 WSL2 Ubuntu 24.04 使用 GCC 13.3 对 Debug 安装包和消费者同时启用消毒器，使用 `-fno-pie` 和 `-no-pie`，ASan/UBSan 含泄漏检查与 TSan 各 10/10 通过。

仓库检查 40/40 通过，默认 CTest 名单与 CR2 一致。同线 NS5 基线的 34 个稳定头指纹、头文件及目标清单均未变化。同线和历史比较结果均与 CR2 及 OL6 归档一致。未验证跨版本 ABI。

## 复跑与归档

在 C++23、CMake、Ninja 和 Python 环境中选择新目录。Windows 在 VS 开发环境用 `py -3` 替换 `python3`。

```sh
cmake -S . -B producer -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build producer --parallel 4
cmake --install producer --prefix "$PWD/prefix"
python3 -B tools/run_gateway_consumer.py --prefix "$PWD/prefix" --evidence-dir "$PWD/gateway" --generator Ninja --client-rounds 30 --recovery-rounds 1 --session-rounds 30
python3 -B tests/ci/test_gateway_sessions.py "$PWD/gateway/sessions"
```

Debug 同时更改构建配置并给驱动传 `--config Debug --client-rounds 5 --recovery-rounds 1 --session-rounds 5`。三个轮次参数均默认 1。CR3 单独报告，原 GW 清单仍为 23 项。

本地 `out/cr3/` 下的 `summary.json` 保存文件指纹、二进制摘要和结果，`review.html` 支持离线查看。双端四组普通构建的证据在 `{win,linux,win-debug,linux-debug}/gateway-final/sessions/`，两组消毒器证据在 `{ASAN_UBSAN,TSAN}/checked/`。各组均含清单、逐进程输出、错误流、JUnit 和 verified.json。另见 `linux/mutation/`、`before-controls.log` 和 `verified-guards/checks.log`。

## 边界与下一阶段

网关空闲检查采用可控逻辑时钟。客户端到期使用真实定时器。迟到回复在真实解码后延迟交付，未模拟 TCP 流内字节乱序。本轮只覆盖单网关、有界队列和明确的顶替顺序。后续 CR4 建议先登记重连、队列及输出上限，再观察集中重连时两个网络循环上常驻玩家的实收。未启动 CR4 或 HP0，未推送、合并或触发远端 CI。
