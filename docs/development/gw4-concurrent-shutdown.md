# GW4 并发停服与资源收敛

在 `4da3cfb` 和保留的 GW0–GW3 工作区上，[独立安装包消费者](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)增加八个独立进程，覆盖 [GW0 验收矩阵](gw0-gateway-lifecycle.md)的 GW4-01 至 GW4-04。使用真实回环 TCP 和六个公开导出目标。GW4 未修改库实现、公开头文件、导出目标或 API 基线。HP0 保持暂停。

## 从停服请求到资源释放

M 管理服务器和会话索引，N 持有连接和读写状态，L 执行逻辑批次。外部协调线程持有对端、控制测试暂停点并限时等待。各循环都不等待需要自己推进的停服结果。回调可以发起停服，服务器在回调退出后的 M 任务中释放。

[停服契约](../../intents/modules/graceful_shutdown.intent.md)将显式排空或强关的完成与析构中断分开。[网关契约](../../intents/usecases/game_server_pipeline_demo.intent.md)另行要求核对已接纳的命令、回复、广播和会话操作。TCP 接纳后的完整帧由协作对端逐字节验证。尚在 M 上的旧代回复仍由网关负责撤销。

| 矩阵 | CTest | 必须观察到的行为 |
|---|---|---|
| GW4-01 | [gateway.drain-empty](../../tests/cmake/gateway_install_consumer/main.cpp) | 无连接，两个工作线程已启动且均退出。初始 0，强关 0 |
| GW4-01 | `gateway.drain-idle` | 两名玩家收到登录确认。等待连接和上层输出占用清零后停服。初始 2，强关 0 |
| GW4-01 | `gateway.drain-output` | 慢端暂停读取且输出达到高水位。停服后对端读完 4,194,308 字节并收到 EOF。初始 2，强关 0 |
| GW4-02 | [gateway.timeout](../../tests/cmake/gateway_install_consumer/ForcedStop.cpp) | 对端收到 FIN 后保持写端开启，1 秒期限到达后得到 `ForcedAfterTimeout`。初始 1，强关 1 |
| GW4-02 | `gateway.upgrade` | 同样保持写端开启，在期限前连续调用两次 `stop()`，得到 `ForcedByImmediateStop`。初始 1，强关 1 |
| GW4-03 | [gateway.pending-stop](../../tests/cmake/gateway_install_consumer/PendingStop.cpp) | 首条处理器内停服，已取出的两条各处理一次，队列丢弃一条。两个广播目标分别发送和撤销。初始 2，强关 0 |
| GW4-04 | [gateway.rebind-stop](../../tests/cmake/gateway_install_consumer/Gateway.cpp) | 旧 TCP 退出，迟到离线和旧回复保留至停服开始。新连接完成往返，慢端仍有积压。初始 2，强关 0 |
| GW4-04 | [gateway.interrupted](../../tests/cmake/gateway_install_consumer/InterruptedStop.cpp) | 析构中断排空。两个观察者在析构返回前均得到 `ServerDestroyed`，初始 1，强关 1。随后验证线程退出、迟到清理和预算归零 |

### 排空与强关的判定

三个正常排空场景均返回 `Drained`。有活跃连接时，[对端](../../tests/cmake/gateway_install_consumer/Peer.h)先核对完整业务数据和 EOF，再统一关闭本地写端。关闭前结果仍未就绪。首个请求、传入零期限的重复请求和完成后请求共享同一结果，对象释放后结果保持可读。两个工作线程分别在退出时通知，M 复核连接和会话索引、准入计数、计时器捕获及连接和端点弱引用。

开发首轮 Windows 的空闲场景中，对端已经收到登录确认，服务器仍有 14 字节等待 IOCP 完成。最终使用各级输出快照等待结算，并在发起停服前复核为零。积压场景则要求慢端连接、一个网络循环、服务器和全局预算仍有至少 64 KiB 待发送量。各层快照独立读取。

两条强关路径都先移除会话绑定，让服务器负责发送 FIN。重复请求不得缩短原期限。断连回调和关闭信息回调各一次，连接保留首个 `GracefulShutdown` 原因，服务器结果指明最终强关路径。M 在原期限后另有一个对照定时器。超时组共取出两个定时器，升级组只取出对照定时器。原计划的 400 毫秒窗口按独立复审意见放宽到 1 秒，以降低繁忙环境中的调度误报。

### 回调停服与并发换代

- **逻辑批次**接纳三条命令，每次取两条。第一条调用停服时，队列仍留七字节。未取出的命令随停止丢弃，已取出的两条仍各执行一次，网关阻止两条输出。停服后的再提交返回 `Stopped`，最终深度和字节数为零。
- **广播与会话**在停服时仍有一个已调度任务占用 16 字节。另一名玩家已实收广播。撤销绑定后，挂起目标恰好一次报告 `OfflineSession`。各线程与全局广播任务和字节清零。此前已接纳的心跳回调收到一次 `Shutdown`，其后被直接拒绝的心跳没有回调。
- **换代与慢读**先在 M 保留传输 1 的请求 1 回复。传输 2 的请求 2 触发[真实背压](../../tests/cmake/gateway_install_consumer/TcpPressure.cpp)。传输 3 接管原玩家并收到请求 3 的新回复。旧连接已断开，仅保留旧绑定值和业务回复。停服开始后先按传输 1 处理迟到离线，复查新玩家索引，再撤销一次旧回复，最后关闭会话。慢端在此期间持续积压，随后读完原帧，三条连接和全部输出预算归零。
- **析构中断**另起进程，在 N 上保留真实积压并暂停该线程。M 析构期间已发布结果，N 此时拒绝新任务并返回 `Shutdown`，外部预算仍未释放。协调线程放行 N，等析构返回后再查执行器返回 `OwnerUnavailable`。外部见证确认断连、关闭和迟到清理各一次，弱引用失效，输出预算与 M 上两类生命周期节点清零。全程不再访问已释放的服务器。

## 复现

按 [GW1 安装步骤](gw1-gateway-consumer.md)准备安装前缀。在仓库根目录用 PowerShell 或 Bash 执行以下命令。第一条在全新临时目录验证 23 项，后续命令用独立构建目录重复 GW4 八项。用 `$PWD` 指定绝对安装路径。多配置生成器在构建和测试时使用 Release。

```sh
python tools/run_gateway_consumer.py --prefix out/gw1-local/prefix --evidence-dir out/gw4-local/evidence
cmake -S tests/cmake/gateway_install_consumer -B out/gw4-local/consumer -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$PWD/out/gw1-local/prefix"
cmake --build out/gw4-local/consumer --config Release --parallel 2
ctest --test-dir out/gw4-local/consumer -C Release -R '^gateway[.](drain-.*|timeout|upgrade|pending-stop|rebind-stop|interrupted)$' --repeat until-fail:30 --no-tests=error --output-on-failure
```

[CI 证据校验](../../tools/verify_ci_evidence_set.py)要求两个 Release 作业各执行全部 23 项。仅复查归档时允许两端同为四项、十项、十五项或都没有网关报告。[工作流回归](../../tests/ci/test_workflow_jobs.py)覆盖旧版冒充当前、混版、缺项、单边、替换用例和未运行等错误输入。

## 本地验收记录

| 环境 | 网关 | 额外重复 | 默认套件 | 原安装包检查 |
|---|---:|---:|---:|---:|
| Windows IOCP，MSVC 19.52 Release | 23/23 | 690/690 | 141/141 | 2/2 |
| WSL2 Ubuntu 22.04 epoll，GCC 14.3 Release | 23/23 | 690/690 | 141/141 | 2/2 |
| WSL2 Ubuntu 24.04，GCC 13.3 Debug ASan/UBSan，含泄漏检查 | 23/23 | 230/230 | 未运行 | 未运行 |
| WSL2 Ubuntu 24.04，GCC 13.3 Debug TSan | 23/23 | 230/230 | 未运行 | 未运行 |

四组分别使用新构建的安装包，关闭内部测试、实验目标和基准。每项 Release 额外 30 轮，两组消毒器各 10 轮。换代组合在 Windows 和 Linux 的 30 次 Release 重复中，发起停服时服务器输出占用分别为 4,128,772 和 4,161,540 字节。实际判据为持续背压、逐字节实收、无跨代错发及最终占用清零。

默认套件及原安装包检查使用同源 GW0 构建复跑。Windows Ninja、Visual Studio 18 2026 x64 和 Linux 受限并行入口另用全新临时目录运行，各通过 23/23。Visual Studio 报告多配置构建忽略 `CMAKE_BUILD_TYPE`，并提示临时目录可能影响增量构建。实际构建显式选择 Release，每次重新生成。

Windows 另按上面的复现步骤筛选 GW4 八项，每项 30 轮，240/240 通过。这组复跑与上表的 1,840 次重复分开统计。首次使用相对安装路径时 CMake 未找到包，改用绝对路径后完成验证。

公开 API 清单和 37 项仓库检查通过。34 个稳定头文件的规范化公开内容与 `4da3cfb` 一致，指纹符合当前清单。对照 [NS5 受审基线](../../api/baselines/v0.3.1-ns5-reviewed.json)，同一兼容线无变化，无需兼容性决策或稳定接口复审。对照 `v0.2.0-phase4-preview` 的跨版本历史差异与 GW0 记录一致。以上检查针对源码接口。独立只读复核覆盖八项场景及最终时序调整，未发现阻断项。

本轮结论限于本地受控时序。以旧 TCP 已退出、旧代业务清理跨越停服边界的方式验证并发换代。未运行远端 CI，GW5 的同一候选提交双端 Debug、长时间混合运行及正式合入验收另行执行。
