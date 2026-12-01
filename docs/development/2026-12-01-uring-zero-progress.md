# io_uring 回调批次一次零进展后的关闭清算

在 `f016487e2b100e76d0c157e295bb7c26f60056ab` 的实验性 Linux Pump 上，已接纳的 Send 与新 Recv 同批提交时，若这一次提交返回 0，Pump 立即进入 Quiescing。后续提交恢复后，三个已接纳身份各交付一次终态通知，两个 lease 均在 stopped 回调前释放，最终结果为 `DrainedAfterFailure`。本次验证未发现需要修改实现的问题。

## 实测

从上述提交的 Git 归档编译库及两项现有合同。WSL2 Ubuntu 24.04.4、内核 `6.18.58.1-microsoft-standard-WSL2`，i5-14600K，分配 12 个逻辑 CPU。GCC 13.3.0、CMake 3.28.3、Ninja、Release、C++23，strace 6.8。两个进程使用同一个探针二进制，各自只使用一对本地 stream socket、两个 SQ 条目、两个 operation slot、每轮一个通知。

| 本次观测 | 对照，回调主动 quiesce | 第 2 次 enter 注入 0，随后恢复 |
| --- | --- | --- |
| 各次 enter 的请求量 → 返回量 | 1→1，2→2，2→2 | 1→1，2→0，2→2，2→2 |
| Quiescing 激活 / driveFailures | 1 / 0 | 1 / 1 |
| 接纳身份 / 终态通知 / cancel CQE / stopped | 3 / 3 / 2 / 1 | 3 / 3 / 2 / 1 |
| 物理余额 | 活跃操作、待提交、待收 cancel CQE、待取通知及 owned bytes 均为 0 | 同左 |
| 终态 | `Drained` | `DrainedAfterFailure` |

独立探针对身份、字节、lease 生命周期及 stopped 顺序作断言。对已在途的 Send，正常完成时验证对端的字节，取消获胜时接受 Cancelled。未提供第二个入站字节，因此重挂的 Recv 等待取消。此次两个 cancel CQE 的实测计数不等于两个目标都已取消。仓库原有 Pump 与 Engine CTest 同基准通过 2/2。

上述表格只覆盖单次、可恢复的零返回。若内核长期不能推进，这份证据没有给出停机时限。性能与 HP0 未在本项中测量。

## 重跑

需要支持本包所需 io_uring 操作、且允许 strace 跟踪本用户测试子进程的 Linux 环境。下列命令从含探针的工程根目录执行。保留 `base` 可复用原始库版本，也可换成要复核的提交。探针源码放在 [test_io_uring_zero_progress_probe.cpp](../../tests/contract/io_engine/test_io_uring_zero_progress_probe.cpp)。

```bash
set -euo pipefail
base=f016487e2b100e76d0c157e295bb7c26f60056ab
run=$(mktemp -d)
mkdir "$run/source"
git archive "$base" | tar -xf - -C "$run/source"
build="$run/build"
cmake -S "$run/source" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGAMENET_ENABLE_EXPERIMENTAL=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build "$build" --parallel 4 --target gamenet_io_uring_event_loop_pump_contract gamenet_io_uring_contract
ctest --test-dir "$build" -R '^contract\.io_engine\.test_io_uring_(event_loop_pump|completion_engine)$' \
  --output-on-failure --no-tests=error --timeout 12 --output-junit "$run/contracts.xml"
c++ -std=c++23 -O3 -DNDEBUG -I "$run/source/include" tests/contract/io_engine/test_io_uring_zero_progress_probe.cpp \
  "$build/src/experimental/io_uring/libgamenet_experimental_io_uring.a" \
  "$build/src/core/libgamenet_core.a" -pthread -o "$run/probe"
timeout 10s strace -qq -e trace=io_uring_enter -o "$run/control.trace" "$run/probe" control
timeout 10s strace -qq -e trace=io_uring_enter -e inject=io_uring_enter:retval=0:when=2 \
  -o "$run/zero.trace" "$run/probe" zero
grep -E 'io_uring_enter\([0-9]+, 2, 0, .* = 0 \(INJECTED\)' "$run/zero.trace"
test "$(grep -cF '(INJECTED)' "$run/zero.trace")" -eq 1
```

原始运行使用工作区根目录下的 `out/goal-evidence/uring/`，其中 `build.sh`、`probe.sh` 是实际运行脚本，`contracts.xml`、`control.log`、`zero.log`、两份 `.trace` 与 `identity.log` 保留原始结果。注入只替换了指定测试子进程的那一次系统调用返回值。原始探针 SHA-256 为 `e313b75362bed046a87ac5c572cbc0b7047f98a4655fa60d4c58449322b42460`，实验库 SHA-256 为 `fbf15515510c1b1dc012552bbe38713361c0cae269af5d493b31e1adbb8b1fb9`。

## 故障时序与不变量

1. owner 在第一个 Recv 通知内调用 Pump 的 `enqueueSend`，再由 `enqueueRecv → flushAccepted → flushOrFailClosed` 一起提交。此时两项已经接纳；若提交失败就直接丢弃，调用方将无法得到对应的终态。
2. `flushOnce` 只为内核实际接纳的前缀设置 submitted。返回 0 时两个条目仍在 pending 队列。Pump 调用 `recordDriveFailure → beginQuiesceInternal`，随后同一回调再次发送得到 `RejectedQuiescing`。若仍接纳新业务，故障发生后的关闭边界就会继续移动。
3. Engine 的 `driveQuiesce` 先提交 pending 条目，再取消仍活跃且已提交的精确身份。取消 CQE 归还取消请求的账，目标 CQE 经 `publishTerminal` 转移 payload 与 lease；错把前者当成目标退役，后续目标通知可能失去对应的数据。
4. Pump 的 `driveOneTurn → takeNextNotice → dispatchNotice` 在 owner 上消费目标通知，`tryFinishStopped → finishStopped` 检查物理静默、移除源、执行 stopped 回调，最后发布 future。提前发布会让消费者在仍有通知或内核工作时释放 owner。

## 自测

运行上面的两种模式，只看 `.trace` 先解释注入组多出的那一行。再预测去掉 `-e inject=...` 却继续传入 `zero` 时，最先失败的是哪条断言，为什么 3 个通知的计数无法单独证明零进展逻辑已执行。

<details><summary>定位提示</summary>

从探针的 seed 通知转到 [Pump 的提交、quiesce 和停止路径](../../src/experimental/io_uring/IoUringEventLoopPump.cc)，再看 [Engine 的 flushOnce、driveQuiesce 和 publishTerminal](../../src/experimental/io_uring/IoUringCompletionEngine.cc)。

</details>

<details><summary>参考答案</summary>

2→0 后同一批还需 2→2 的提交，接下来才可提交取消。无注入而传入 zero 时，探针不会主动 quiesce，第二次 enter 已成功。seed 回调检查的 `quiesceActivations == 1` 此时为假。两组最后都能收到三个通知，区分它们还需核对系统调用返回、当场关闭接纳及 `driveFailures`。

</details>
