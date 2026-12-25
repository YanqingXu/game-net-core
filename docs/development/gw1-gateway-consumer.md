# GW1 使用安装包验证真实 TCP 游戏网关

本地验证以 `4da3cfb` 和保留的 GW0 工作区为起点。[测试工程](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)使用六个公开导出目标，只有测试进程中存在网关逻辑。它不链接示例，不读取私有头文件，不安装新接口。HP0 保持暂停。

## 运行方式

在仓库根目录执行下列命令。使用具备 C++23 编译器的环境，Windows 可在 Visual Studio 开发者终端中运行。保存 JUnit 需要 CTest 3.21 或更高版本。

```sh
cmake -S . -B out/gw1-local/producer -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF
cmake --build out/gw1-local/producer --config Release --parallel 2
cmake --install out/gw1-local/producer --config Release --prefix out/gw1-local/prefix
python tools/run_gateway_consumer.py --prefix out/gw1-local/prefix --evidence-dir out/gw1-local/evidence
```

[验证入口](../../tools/run_gateway_consumer.py)要求给定安装目录内只有一份 GameNetCore 包配置。它将独立工程复制到全新临时目录。当前执行 GW1 原四项、[GW2 六项换代场景](gw2-session-replacement.md)、[GW3 五项过载场景](gw3-backpressure.md)及 [GW4 八项停服场景](gw4-concurrent-shutdown.md)，下文保留 GW1 阶段的独立结果。可通过 `--generator`、`--architecture` 指定生成器和架构。也可以把整个测试工程移到其他目录，直接用 `CMAKE_PREFIX_PATH` 指向安装前缀。

## 断言与证据

[网关](../../tests/cmake/gateway_install_consumer/Gateway.cpp)在管理线程持有服务器、会话和路由表。每个网络线程只操作所属连接的上下文和分帧器。逻辑线程处理有界 GameCommandQueue 的命令，将结果投递回管理线程。管理线程复核原绑定，网络线程在单播前再次检查。广播由 Dispatcher 保留目标凭证并在发送前复核。

[客户端](../../tests/cmake/gateway_install_consumer/Peer.h)独立构造大端长度前缀，循环处理短读写。[测试协调线程](../../tests/cmake/gateway_install_consumer/main.cpp)驱动真实回环 TCP 和有限等待。所有断言在 Release 中有效。每个场景使用独立端口，单进程超时 30 秒。

| [GW0 矩阵](gw0-gateway-lifecycle.md) | CTest | 验证范围 |
|---|---|---|
| GW1-01 | `gateway.owners` | 两个玩家各有一个连接，分别经过两个网络线程。管理、逻辑与网络共四个不同线程。两条单播命令和一次双目标广播均逐帧核对 |
| GW1-02 | `gateway.framing` | 首帧在收满 2 字节和 7 字节时分别确认未产生完整帧。两端各发五条合并指令，按 2、2、1 帧处理，恰有两次同线程续调。两次广播分别核对两个目标的顺序和内容 |
| GW1-03 | `gateway.binding` | 绑定挂起时先断开、第三帧超限、第二帧令总量超过 8 字节。三个迟到完成均拒绝。第四次恰好缓存两帧共 8 字节，先收到确认，再按序收到两条回复。四个定时器捕获均释放 |
| GW1-04 | `gateway.idle` | 空闲期限 1 秒。600 毫秒时两名玩家刷新活动，1100 毫秒时两人再次收发。1800 毫秒只有第二人活动，2200 毫秒恰好过期一人。重复扫表无额外过期，2400 毫秒第二人仍可往返 |

两个控制条件保证结果可重复。分帧用例记录网络回调的真实输入长度，在连接 owner 上收齐约定的五帧字节后再一次性喂入分帧器。空闲用例通过 SessionManager 的公开时间参数推进期限。两者都保留实际网络收发、跨线程投递和 TCP 关闭。

未跟踪的 SessionBinding 允许无绑定调用，`isCurrent()` 可为真。判断玩家在线时还要核对 `tracked()` 和管理线程上的索引。停服前分别记录逻辑提交、处理、输出、端点接纳和对端接收。跨线程日志行可能交错，使用传输标识、代际和请求号关联。

停服封闭上层接纳，观察 `Drained`、初始连接数和零强关。协作对端在预期报文后必须读到 EOF，拒绝额外字节。只有溢出和空闲强关允许连接重置。线程退出后在管理线程核对连接弱引用、端点、会话双索引、逻辑积压、广播每个目标的终态及预留、TCP 输出占用和定时器捕获。

## 本地验收

| 环境 | 独立消费者 | 四项额外重复 | 原默认套件 | 原安装包检查 |
|---|---:|---:|---:|---:|
| Windows IOCP，MSVC 19.52 Release | 4/4 | 120/120 | 141/141 | 2/2 |
| WSL2 Ubuntu 22.04 epoll，GCC 14.3 Release | 4/4 | 120/120 | 141/141 | 2/2 |
| WSL2 Ubuntu 24.04，GCC 13.3 Debug ASan/UBSan，含泄漏检查 | 4/4 | 40/40 | 未运行 | 未运行 |
| WSL2 Ubuntu 24.04，GCC 13.3 Debug TSan | 4/4 | 40/40 | 未运行 | 未运行 |

GW1 用四份关闭内部测试钩子的新安装包验证。原默认套件和原安装包检查沿用同一库源码的 GW0 构建重新执行。Windows 使用 Ninja 并额外核对 Visual Studio 18 2026 x64，Linux 验证了受限并行的 CI 构建入口。

[CI 配置](../../.github/workflows/ci.yml)在两个 Release 作业安装之后执行独立消费者。每端输出 `gateway/junit.xml` 和 `gateway/ctest.log`，单项保留至多 64 KiB 输出。GW1 归档包含每端四项，当前 `--require-gateway` 要求见 [CI 证据规则](ci.md)。保留原 141 项与两项安装包检查各自的统计。旧版证据复核可省略该选项。

本轮覆盖正常往返、绑定等待阶段清理与空闲过期。并发换代、持续慢读隔离、强制停服组合和长时间运行留待 GW2–GW5。以上结果来自本机，未执行远端工作流。
