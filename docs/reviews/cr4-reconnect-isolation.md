# CR4 集中重连与在线玩家隔离评审

依据 [CR0 矩阵](../development/cr0-client-recovery.md)和 [CR4 压力契约](../development/cr4-reconnect-isolation.md)，在 main `7a78d52e` 加本地 CR0–CR3 的工作区继续推进。开始前核对 CR3 归档的 41 个文件指纹。继续使用[独立安装包消费者](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)，新增 `--cr4`。核心实现、安装头、协议、导出目标和工作流未改动。

**本地验收与独立只读复核通过。** 90 个独立进程共完成 180 轮混合压力。六个已下线客户端每轮同批恢复，合计 1,080 次。两名原常驻合计收到 1,800 条心跳回复，其中 360 条在六个 JOIN 尚未完成时实收，720 条在逻辑队列仍满时实收。每轮恢复到两名原常驻，最终 90 次均以零在线 Drained 退出。

## 事件与归属

[场景驱动](../../tests/cmake/gateway_install_consumer/Burst.cpp)让十个 TcpClient 由循环 C 持有，另一个真实 TcpClient 由循环 S 持有。客户端对象跨两轮复用。服务端使用原有管理循环 M、逻辑循环 L 与两个网络循环 N。alice 和 bob 位于不同的 N。六人组由四个生产者、excess 和 swapA 组成。swapA、swapB、swapC 轮流绑定同一玩家。只有 slow 经[回环中继](../../tests/cmake/gateway_install_consumer/Relay.h)接入。

[服务端检查](../../tests/cmake/gateway_install_consumer/BurstGateway.cpp)按 transport 查找原绑定。M 按收到 JOIN 的逆序完成每批认证，避免把 transport 编号当成绑定顺序。连接建立时的客户端源端口与 N 记录的远端端口对应。中继的两段连接分别核对。单个 N 的分配与发布保持先后，跨 N 允许交错。正式样本有三个进程实际观察到跨 N 接入记录逆序。

| 路径 | 运行时检查 | 两端合计 |
|---|---|---|
| CR4-01 集中恢复 | 六个实例先完成首代登录和下线。每轮由同一 C 任务连续发起六个 tryConnect。M 看到九条活动连接，仅三条已在线。两条常驻回复实收后才释放六项待绑定 | 180 个六人批次，1,080 次重新登录 |
| CR4-02 条数饱和 | 两条常驻输出已到 M。L 在队列外暂停，四项共 32 字节。拒绝 excess 并关闭，swapB 顶替 swapA。放行两条输出，实收后队列仍满，再放行 L | 180 次条数拒绝，360 条满载实收 |
| CR4-03 字节饱和 | 两项共 64 字节。再次拒绝 excess，swapC 顶替 swapB，旧心跳及离线均不改变新绑定。两次拒绝后分别等待原连接释放，重新登录并发新请求 | 180 次字节拒绝，360 条满载实收。两种饱和合计 360 次恢复往返及 360 次顶替 |
| CR4-04 慢读隔离 | 每轮在大帧发送后、批量绑定后、两次队列放行前和恢复转发前检查真实 N。确认慢读者暂停、待发不低于 64 KiB，核对同 N 与另一 N 的实收。逐字节核对 4 MiB 载荷和长度头，待发回零后再发 PING | 900 个占用检查点，180 次大帧完整实收和恢复往返 |
| CR4-05 回收 | 临时客户端退出后，核对双索引、原常驻路径、连接与端点弱引用、临时会话、计时捕获、队列和发送预算。第二轮后再释放常驻与客户端循环 | 270 个临时记录回收点，90 次三观察者共享排空，零强关 |

共 6,840 项客户端发送，其中 2,700 次登录、3,780 条获接纳的业务命令均完成实收，360 条被拒绝的命令没有处理器执行或业务回复。拒绝只在原连接上撤销一次待收项。服务端通过 QueueFull 和原绑定确认拒绝来源，客户端单独观察断开。仅凭客户端 EOF 不能确定队列拒绝。关闭首因中 1,980 次为 GracefulShutdown，720 次为 PeerEof。

## 失败、修订和独立复审

- 初版暂停 S 的应用消费。Windows 首次高水位通知后，M 观察到循环仅余 4 字节待发，触发占用断言。双端改用原 CR2 回环中继，上游请求 16 KiB 接收缓冲，协调者在两轮高压阶段都不读上游。发起及收取大帧的仍为真实 TcpClient。保留 64 KiB 阈值、4 MiB 载荷及全部冻结轮次。正式样本中，Windows 各检查点慢读连接待发均为 2,097,156 字节，Linux 为 4,136,964 至 4,161,540 字节。
- Linux Debug、ASan/UBSan 出现中继先于 S 报告连接的真实样本。初版回放误退，现要求两者均先于网关读取 JOIN，允许合法交错。初版还放过接入早于发起、拒绝断开早于 deny、顶替断开早于新 JOIN 三种记录。现按接入源、每个 N 的局部顺序、实际末片和回调顺序逐项校验。
- [回放器](../../tools/verify_gateway_burst.py)与[反例](../../tests/ci/test_gateway_burst.py)保留两 N 交错、按字节分片、中继两种顺序和不同目的地复用源端口的正例。每组首轮均拒绝 109 个事件反例和 10 个归档反例。首轮 Windows Release 驱动在新增反例后暴露了旧回放漏判，修订后六组均从新证据目录完整复跑。初版结果不计入正式统计。
- Linux 临时消费者副本单独漏发 bob 的已承诺回复，alice 实收后仍停在条数满载状态，未放行 L。最先触发的是更早登记的 slow 期限。另一个副本只改动 bob 回复末字节，两个 N 均已记录发送接纳，客户端逐字节检查立即判退。两次变异均未进入项目源码。
- 独立子代理只读复审契约、C++ 生命周期、中继、真实压力和事件偏序，并在修订后确认阻断项闭环。构建、执行与归档均由主工作区完成。

## 双端验证

| 检查 | Windows IOCP | WSL2 Linux epoll |
|---|---:|---:|
| Release 默认 CTest | 141/141 | 141/141 |
| Release 安装消费者、原 GW | 2/2，23/23 | 2/2，23/23 |
| Release CR1、CR2、CR3、CR4 进程 | 30、1、30、30 全通过 | 30、1、30、30 全通过 |
| Debug 安装消费者、原 GW | 2/2，23/23 | 2/2，23/23 |
| Debug CR1、CR2、CR3、CR4 进程 | 5、1、5、5 全通过 | 5、1、5、5 全通过 |
| OL1 三秒窗口数 | 10 | 10 |
| OL2 两轮生命周期、顶替、迟到 | 8、4、4 | 8、4、4 |
| OL3 阶段、临时连接 | 5、16 | 5、16 |
| OL1、OL2、OL3 反例 | 22、34、43 | 22、34、43 |
| OL4、OL4.1 离线检查 | 通过 | 通过 |

Windows 使用 MSVC 19.52，WSL2 Ubuntu 22.04 使用 GCC 14.3。默认套件在 CR0 目录增量构建并重新执行，名单与 CR3 一致。独立消费者使用四个新安装前缀。核对原 GW 清单以及 CR1–CR4 和 Release OL 短测的可执行文件摘要。CR2 仅作兼容性短测。另在 WSL2 Ubuntu 24.04 用 GCC 13.3 对 Debug 安装包与消费者同时启用消毒器，使用 `-fno-pie` 和 `-no-pie`，ASan/UBSan 含泄漏检查与 TSan 各 10/10 通过。

仓库检查 40/40 通过。同线 NS5 的 34 个稳定头指纹、头文件和目标清单未变。同线及历史比较与 CR3 和 OL6 归档一致。未验证跨版本 ABI。

## 复跑与归档

在 C++23、CMake、Ninja 和 Python 环境使用新目录。Windows 在 VS 开发环境用 `py -3` 替换 `python3`。

```sh
cmake -S . -B producer -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build producer --parallel 4
cmake --install producer --prefix "$PWD/prefix"
python3 -B tools/run_gateway_consumer.py --prefix "$PWD/prefix" --evidence-dir "$PWD/gateway" --generator Ninja --client-rounds 30 --recovery-rounds 1 --session-rounds 30 --burst-rounds 30
python3 -B tests/ci/test_gateway_burst.py "$PWD/gateway/burst"
```

Debug 同时更改构建配置并给驱动传 `--config Debug --client-rounds 5 --recovery-rounds 1 --session-rounds 5 --burst-rounds 5`。四个轮次选项默认各为 1，每个 CR4 进程均含两轮完整复压。原 GW 清单仍为 23 项。

本地 `out/cr4/` 中 `summary.json` 记录文件指纹与结果，`review.html` 可离线查看。普通构建正式证据在 `{win,linux,win-debug,linux-debug}/gateway-final/burst/`，消毒器在 `{ASAN_UBSAN,TSAN}/checked-final/`。各组保留进程日志、原始错误流、JUnit、清单和 verified.json。另见 `win/first.err`、`win/first.log`、`before-controls.log`、`linux/mutation/` 和 `verified-guards/checks.log`。

## 边界

本轮关闭自动重试，用协调者同批显式授权控制集中重连。认证、输出和客户端期限来自真实执行，空闲检查使用逻辑时钟。满载阶段验证已接纳的常驻请求能完成，新请求在解除满载后验证。未覆盖无限重试、跨网关重启或长时间耐久。下一阶段建议按 CR0 另验同址重启和并发退出。本轮未启动 CR5 或 HP0，未推送、合并或触发远端 CI。
