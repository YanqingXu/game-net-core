# 慢读端恢复后的交付与关闭验证

本轮以 `f016487e2b100e76d0c157e295bb7c26f60056ab` 为基准，在本地真实 TCP 上检查慢读端恢复后是否按顺序收到全部已接纳字节，以及最后一个端点断连后何时可以退出 base loop。用例复用了仓库的双 worker 广播集成和 `mixed-pressure-recovery` 消费者。

## 同一连接的字节与关闭合同

集成用例在两个不同的 worker 上建立正常端和慢读端，分别广播 16 条 256 KiB 的带序号消息。正常端逐字节收到完整 4 MiB、慢读端仍连接且已经触发 64 KiB 高水回调后，慢读线程才开始 `recv`。现在每次 `recv` 都须匹配尚未接收的预期前缀。接收完全部字节、慢连接待发送字节和广播任务/字节归零、16 条消息各自报告两个接纳后，测试才断开连接。[测试与断言](../../tests/integration/broadcast/test_broadcast_tcp_multi_loop.cpp)

原检查只累加慢端收包长度。对两份隔离的测试副本，在慢端每次成功读取后执行 `bytes[0] ^= 1`，链路和字节数保持一致。旧断言退出 0，新断言在 `remaining.starts_with(chunk)` 处失败。这个对照证实了旧测试的盲区。原始容量样本和正常集成测试使用真实接收字节。

复核 Windows 的完整测试输出时，发现原有重连用例在返回后偶发 `EventLoop pending functor admission is closed`。故障顺序为最后一次 down 回调移除应用持有的端点 → `server.stop()` → `loop.quit()` 封闭 base loop → `TcpServer` 析构清理 → worker 尝试向 base 发布最后一次通知。抛出时的调用栈定位在 `TcpServer::forceCloseAllConnections` 的 `notifyClosed` 与 `EventLoop::runInLoop`。退出时观察到的应用端点数与服务器连接计数均可为零，worker 仍可能在途。两段用例现在都轮询 `stopGracefully()` 返回的 future，要求结果为 `Drained` 且强关数为零才退出。等待期间 base loop 继续处理回调。[关闭合同](../../include/gamenet/core/net/TcpServer.h) · [服务器关闭实现](../../src/core/net/TcpServer.cc)

## 四个慢端和二十个健康探针

Windows 10 x64、Core i5-14600K、IOCP、MSVC 19.52.37029、CMake 4.3.1-msvc1、Ninja Release。编译使用 `/O2 /Ob2 /DNDEBUG -std:c++latest -MD`，native tuning 和 benchmark instrumentation 均关闭。容量可执行文件 SHA-256 为 `c064031c4b8e327d151c41e7aa36e7deca62103e8343e67c132a3b477a31737b`。本轮只判断功能与清算；没有配对基准或固定机器性能样本，HP0 继续 `DEFER`。

| 观察项 | 本次实测 |
| --- | --- |
| 广播接纳和拒绝 | 64 次端点发送中接纳 36 次，其余 28 次都由连接级限额拒绝 |
| 慢端收到的广播 | `36 × 32,768 = 1,179,648` 字节，与接纳量一致 |
| 持压与恢复 | 4 个连接处于过载，待发送共 917,504 字节。开始读取后，待发送量与广播任务、字节连续 250 ms 都为零 |
| 并行健康探针 | 20/20 接纳且逐字节回显一致，服务端记到 20 个断连，四类探针失败均为零 |
| 退出清算 | 2 个读线程恰好接管 4 个慢连接，4 个到达终态。退出后记录的 AcceptEx 固定池、IOCP 完成批次和连接读存储均为零 |

v3 合同逐字节核验健康探针，对慢端核验汇总接收量和终态计数。慢端在服务端发起关闭后观察到的 socket error 也计入终态。该容量运行没有分别记录四个慢端的 EOF 或关闭结果枚举。逐字节慢端交付和显式 `Drained` 来自上面的双 worker 集成；单连接的真 EOF 与此前已接纳的有序字节序列另由 `test_tcp_connection_cross_thread_shutdown` 同版本验证。[容量合同](capacity_profile.md) · [广播意图](../../intents/modules/broadcast.intent.md) · [EOF 断言](../../tests/contract/tcp_connection/test_tcp_connection_cross_thread_shutdown.cpp)

## 复核方式

以下命令从工作树根目录运行。Windows 构建使用已加载 `D:\VS2026\VC\Auxiliary\Build\vcvars64.bat` 的 x64 开发环境。首次用 VS 生成器探测编译器失败后，Ninja 配置成功。

```powershell
$dir = '../goal-evidence/consumer'
cmake -S . -B "$dir/win" -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=ON
cmake --build "$dir/win" --target gamenet_capacity_profile --parallel 5
& "$dir/win/benchmarks/gamenet_capacity_profile.exe" --scenario mixed-pressure-recovery `
  --connections 4 --threads 2 --messages 16 --payload-bytes 32768 `
  --low-water-bytes 32768 --high-water-bytes 65536 --hard-limit-bytes 262144 `
  --server-send-buffer-bytes 4096 --recovery-threshold-bytes 0 `
  --pressure-settle-ms 500 --recovery-stable-ms 250 --timeout-ms 30000 --iocp-accept-depth 8 `
  --probe-rate 20 --probe-duration-ms 1000 --probe-batch-size 4 --probe-concurrency 2 `
  --probe-payload-bytes 32 --probe-connect-timeout-ms 1000 --reader-concurrency 2 `
  > "$dir/mixed-pressure-windows.json" 2> "$dir/run.stderr.log"
py -3 tools/validate_capacity_profile.py --expected-platform windows --expected-backend iocp --expected-build-type Release --expected-connections 4 "$dir/mixed-pressure-windows.json"
cmake -S . -B "$dir/win" -DGAMENET_BUILD_TESTING=ON
cmake --build "$dir/win" --target gnt_contract_tcp_connection_0a7b4f91a3 gnt_contract_tcp_server_08fdb50c96 gnt_contract_tcp_connection_3a9321c7b2 gnt_integration_broadcast_9e07c4329b
ctest --test-dir "$dir/win" -R 'test_tcp_connection_(high_water_mark|cross_thread_shutdown)$|test_tcp_server_stop_active_write$' --output-on-failure
ctest --test-dir "$dir/win" -R 'integration.broadcast.test_broadcast_tcp_multi_loop$' -V --repeat until-fail:5
```

容量程序及仓库 JSON 校验器均退出 0。原始 JSON SHA-256 为 `745cc6177fa73559a120d47900d26c49dd4410be6b918276bc3d53fec1a7f849`。Windows 上三个相关合同通过 3/3。加入前缀和关闭结果断言后的广播集成在 Windows 连续通过 5 次，5 次详细输出均无回调异常日志，在 WSL Ubuntu 24.04 上通过 1/1。该集成测试文件 SHA-256 为 `8eeb02170a3808f5de1e36b62ebfc5e548b16d460e88327507ada0a9fc71fff0`，Windows 测试二进制为 `70c47eca8c9dd8d67a961cc252408e7c72b611893ec0d657a78bddf54cb82cdc`。

本机 `../goal-evidence/consumer/` 保留原始 JSON、构建日志、`validator.log`、三个合同的 `contracts.log`、集成的 `broadcast.log`/`broadcast.xml`、`linux-broadcast-final.log`/`linux-broadcast-final.xml`、错字节对照的 `control-exits.json` 和 `control-after.stderr`。该目录还保留收尾修正前的 `broadcast-before-teardown-review.log` 和抛出时的 `identified-worker-*.log`。容量样本的具体接纳计数允许随调度变化，恒等式和终态断言应始终成立。

## 掌控练习

**源码调用链。** 基础 loop 上 `BroadcastRouter::route` 生成计划，`BroadcastDispatcher::dispatch` 把持有 payload 的任务投递到目标 owner。任务调用 `TcpTransportEndpoint::send` → `TcpConnection::trySend`。Windows 的写完成推进队列，释放已接纳输出。慢读线程验证收到的字节，base 分别观察 dispatcher 和 slow connection 的余额。最后 `TcpServer::finishAggregateStopInLoop` 完成 worker join 并兑现 future。[广播调度](../../src/broadcast/BroadcastDispatcher.cc) · [TCP 适配器](../../src/transport/TcpTransportEndpoint.cc) · [连接实现](../../src/core/net/TcpConnection.cc)

- 接纳、拒绝和实际接收量必须分开记录。把拒绝计入接纳会产生永远收不到的字节。
- 一次 `recv` 可以跨越广播消息边界。比较位置只能随实际匹配的字节数移动，否则会掩盖错序或同长度替换。
- 工作线程只读已经构造完的预期序列。读完后发布完成标志，base 继续等待输出和 dispatcher 余额清空。提前关闭会丢掉已接纳输出。
- server down 回调可以先于 worker 退役。接收 `Drained` 之后再关闭 base 的调度通道，worker 才有机会完成最终通知。

**自己试一次。** 在测试副本里，把慢端本地接收缓冲区缩为 997 字节。预测哪些断言以及哪个进程观察到的值应该保持不变。然后在每次正数 `recv` 后只翻转 `bytes[0]`，预测失败位置并核对。

<details><summary>定位提示</summary>

依次查看 `verifyNonReadingPeerDoesNotBlockAnotherOwnerLoop` 中负责构造 `expectedBytes`、启动 `slowReader`、检查 `dispatchProgress` 与关闭连接的四段代码。要查提前退出，请从 `stopServerThenQuit` 和 `finishAggregateStopInLoop` 两端跟踪 future。

</details>

<details><summary>参考答案</summary>

较小的缓冲区只改变可观察到的分片和读取次数。两端各收 4 MiB、消息顺序、两端的接纳次数和最终余额应一致。翻转字节后长度仍正确，慢端会在第一次受影响的分片上因预期前缀不匹配而失败。正常端的内容检查是独立观测点。

</details>
