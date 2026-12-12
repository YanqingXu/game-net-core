# io_uring 连续提交失败与停机清算 · 2026-12-12

从 `main@4beef24` 出发，扩展[单次零返回实验](2026-12-01-uring-zero-progress.md)。
这次复现了三种现象。持续无法提交会占满 owner 线程，未提交的后缀会阻挡已完成的前缀，
连续的 `EINTR` 会让 owner 留在一次系统调用的重试循环中。
修复范围为显式开启的 Linux 实验组件。默认 epoll、Windows IOCP 和公开头文件保持原状。

## 同一探针的对照

在 WSL2 Ubuntu 24.04、Linux 6.18.58.1、GCC 13.3、CMake 3.28.3、Ninja Release 下，
[探针](../../tests/contract/io_engine/test_io_uring_zero_progress_probe.cpp)使用真实 ring、
两个 SQ 条目、两个操作槽及每轮一个通知。初始 Recv 的回调接纳 Send 和下一次 Recv。
测试只在指定的提交点注入 0 或 errno。部分提交让内核实际消费一个 SQE。
对照使用基线 EventLoop、Pump 和只加入相同注入入口的基线 Engine。

| 场景 | 基线 | 修复后 |
| --- | --- | --- |
| `control` 主动停机 | 通过 | `Drained` |
| `zero` 单次零返回 | 通过 | 一次驱动失败后清算 |
| `sustained-zero` 等 owner 定时器解除故障 | 22,253 次失败，线程 CPU 40.107 ms | 40 次失败，线程 CPU 0.471–0.547 ms |
| `partial-error` 已提交 Send，Recv 连续 EIO | 2 秒超时 | 先收到 Send 通知和正确字节，再恢复 Recv 提交 |
| `cancel-error` 取消请求连续 EIO | 通过 | 取消请求与取消 CQE 数相等 |
| `quit-error` 回调中 quit，提交持续 EIO | 23,269 次失败，线程 CPU 40.001 ms | 39–40 次失败，线程 CPU 0.495–0.662 ms |
| `interrupt` 单次 EINTR | 通过 | 即时恢复，零驱动失败 |
| `sustained-interrupt` 连续 EINTR | 2 秒超时 | owner 定时器、另一个 socket 和排队任务都能执行 |

两项 CPU 对照各取一次基线和三次修复后运行。故障窗口设为 40 ms，按首次注入到恢复提交前的
单调时钟与 `CLOCK_THREAD_CPUTIME_ID` 计量。基线的两次空转均在重试次数断言处失败。
部分提交场景要求先交付成功的前缀才解除后缀错误。持续中断场景要求 owner 自己运行定时器才能恢复。
外部超时保护只负责终止卡住的测试进程。这里的数字用于诊断，不能据此推断原生生产负载或 HP0 收益。

## 停机与所有权

1. [Engine](../../src/experimental/io_uring/IoUringCompletionEngine.cc) 只移除内核消耗的前缀。
   一次提交最多尝试八次以吸收短暂的中断。耗尽预算后返回错误。Quiescing 时刷新失败仍解码一批已到达的 CQE，
   使已完成的目标可以独立交付。取消 CQE 只结清取消请求。
2. [Pump](../../src/experimental/io_uring/IoUringEventLoopPump.cc) 首次失败就关闭接纳。
   回调可在同一 owner 上再次发送、取消或退出。当前轮先交付已就绪通知。
   生命周期回调重试仍失败、有待提交工作且没有剩余通知时，才延迟下一轮。
3. [EventLoop](../../src/core/net/EventLoop.cc) 复用现有节点和代际，
   同一批重试共用首个节点设定的 1 ms 截止时间。节点继续计入待清算数，到期后按正常预算调度。
   只有无其他就绪工作时 epoll 才能等到该期限。Running 时还取更早的定时器期限。
   quit 后仍保留重试，普通定时器不会被用来驱动停机。没有新增跨线程入口，
   外部命令继续由 Adapter 经有界 owner 队列转交。
4. 每个接纳身份恰好交付一次。目标通知消费前保留其 lease。
   停止回调只执行一次，回调内 future 仍未就绪，此时已无活跃操作、待提交项、待收取消完成、
   就绪通知或持有字节。驱动失败后只有全部清算才能发布 `DrainedAfterFailure`。
   **若内核永远不再推进，future 将继续等待，没有停机时限保证。**

## 重跑

在支持这些 io_uring 操作的 Linux 上，从仓库根目录运行以下命令。
独立测试目标单独编译 Engine 和 Pump，故障注入不会进入安装库。

```bash
set -eu
b=out/io-uring-p0/release
cmake -S . -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_ENABLE_EXPERIMENTAL=ON
cmake --build "$b" -j 4 --target gamenet_io_uring_contracts
ctest --test-dir "$b" -L experimental --no-tests=error --timeout 10 --output-on-failure
ctest --test-dir "$b" -R 'test_io_uring_zero_progress_probe$' --repeat until-fail:20 --no-tests=error
timeout 10s "$b/tests/gamenet_io_uring_zero_progress_probe" partial-error
```

本地 Windows IOCP 与 WSL2 Linux epoll 默认 Release 各通过 133/133。
Linux 实验构建 Release 通过 144/144，探针连续通过 20 轮。
GCC Debug 与 Clang 18 ASan/UBSan 各通过 12/12。Clang TSan 通过探针、
[Engine](../../tests/contract/io_engine/test_io_uring_completion_engine.cpp) 和
[Pump](../../tests/contract/io_engine/test_io_uring_event_loop_pump.cpp) 三项。
两端 Core echo 均返回成功。Linux 安装消费者通过 1/1，
关闭测试后安装的实验静态库与开启测试的同配置归档逐字节相同。
CPU 归因工作流继续只统计链接该归档的 11 项合同。

本机原始对照位于 `out/io-uring-p0/control/` 和 `out/io-uring-p0/green.log`。
同目录下的 `windows.xml`、`default.xml`、`full-experimental.xml`、`debug.xml`、
`asan.xml`、`tsan.xml` 和 `consumer.xml` 分别记录实际执行的用例。
