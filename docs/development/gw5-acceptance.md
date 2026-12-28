# GW5 游戏网关综合稳定性与合入前验收

以 [GW0 矩阵](gw0-gateway-lifecycle.md)为准。GW0–GW4 在 `47d474c` 固化。用包含 GW5 验收工具的同一候选提交完成下列检查，分别保存提交、构建配置、JUnit、运行日志和复核结果。HP0 保持暂停。

## 构建与验证

在 Windows IOCP 和 Linux epoll 上分别运行 Debug、Release 默认套件、原安装包测试及 23 项独立消费者测试。Linux 另跑 ASan/UBSan 和 TSan，保留原 CI 的线程测试选择。网关只通过六个公开目标访问安装包。使用 [GW1 安装步骤](gw1-gateway-consumer.md)准备各配置的独立前缀，向 [消费者入口](../../tools/run_gateway_consumer.py)传递对应的 `--config`。默认 CTest 可能截断输出，消费者保留每项最多 64 KiB。

在仓库根目录用 PowerShell 或 Bash 执行下列命令。示例使用 GW1 Release 安装前缀。重复和耐久验证共享同一份二进制，每次调用使用新的证据目录。

```sh
cmake -S tests/cmake/gateway_install_consumer -B out/gw5-local/gateway -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$PWD/out/gw1-local/prefix"
cmake --build out/gw5-local/gateway --config Release --parallel 2
python tools/run_gateway_endurance.py --build-dir out/gw5-local/gateway --evidence-dir out/gw5-local/rounds --rounds 50
python tools/run_gateway_endurance.py --build-dir out/gw5-local/gateway --evidence-dir out/gw5-local/mixed --seconds 1800
python tools/verify_gateway_traces.py --mixed-log out/gw5-local/mixed/mixed.log
python tools/verify_gateway_traces.py --junit out/gw5-local/rounds/round-001.xml
python tests/ci/test_gateway_traces.py
```

[驱动](../../tools/run_gateway_endurance.py)按 CMake 缓存检查 Release 配置，核对 CTest 清单、命令与运行前后的可执行文件摘要。50 轮中每轮独立运行完整的 23 个进程。耐久模式在一个进程内连续轮换起始场景，每轮覆盖全部 23 项。每个场景重新创建服务器、连接和线程并完成清理，适合观察反复启停及进程内资源释放。它不模拟单个生产实例带持续在线玩家运行。外部和进程内单调时钟均需达到期限，最后一轮须完整结束。超时、进程异常、遗漏、重复或未完成一轮均失败。

## 回执与反向对照

以下记录 GW5 当时的三项反向对照。自 [OL0](ol0-online-lifecycle.md) 起，新报告还需包含在线检查点。重放历史记录时使用对应提交的校验器。

[校验器](../../tools/verify_gateway_traces.py)按轮次、场景、客户端连接顺序及各自收帧序号检查实收内容。网络线程的发送接纳与客户端实收可能交错，按各自序列核对。绑定记录固定会话、传输与代际，旧连接的撤销须归入原目标。命令的排队丢弃、处理、输出和广播的调度、最终接纳及撤销分别清算。

每份完整报告先核对 `gateway.dispatch` 中两个不同目标收到同一新广播，再在内存中分别复制一个目标的回执、篡改换代记录的代际、移除旧目标的 `OfflineSession` 终态。三份错误输入都必须在相应检查处被拒绝，原始记录保留。独立测试还覆盖批次和逻辑清算缺失、重复回执及残缺混合运行。远端 Release 消费者使用同一检查。

## 合入判定

核对独立复审、[API 基线](../../api/baselines/v0.3.1-ns5-reviewed.json)、候选分支与工作流实际 SHA、两端报告和所有必跑项。未解释失败或缺测均不得作为通过。候选分支验收只支持合入前判断。PR 与合并后 CI 需在对应事件发生后分别确认。
