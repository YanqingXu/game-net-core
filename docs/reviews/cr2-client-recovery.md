# CR2 异常断开与自动重连评审

范围为 [CR0 验收矩阵](../development/cr0-client-recovery.md) 中的 [CR2 四条路径](../development/cr2-client-recovery.md)。基线为本地 main `7a78d52e` 及未提交的 CR0、CR1。开始前逐一核对 CR1 记录的 27 个文件指纹。CR2 未改动 Core、安装头、导出目标、协议或工作流。

**本地验收通过。** 六组共 90 个独立进程，1,530 个客户端发送接纳项逐项对应 1,170 个完整实收与 360 个断线终态。90 次自动恢复均有失败及退避执行证据。禁用重试后的显式失败各有一个终端回调。两类停止后都未观察到复活。健康玩家四次中断期间合计收到 360 个心跳回复。每个进程均退至零在线，服务器 Drained，无强制关闭。

## 关键路径与判断依据

[同一个安装消费者](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)以 `--cr2` 启动。[Client.h](../../tests/cmake/gateway_install_consumer/Client.h) 提取 CR1 的逐字节核对和请求期限。[Recovery.cpp](../../tests/cmake/gateway_install_consumer/Recovery.cpp) 在客户端循环 C 保持原来的两个 TcpClient。[Relay.h](../../tests/cmake/gateway_install_consumer/Relay.h) 只由协调者驱动，利用 [Peer](../../tests/cmake/gateway_install_consumer/Peer.h) 读取并传递实际线帧。bob 直连，alice 的四条连接分别经过同一个可暂停监听的回环地址。网关、管理循环 M、逻辑循环 L 及两个网络循环 N 一直运行。

| 路径 | 观察到的因果顺序 | 终态 |
|---|---|---|
| CR2-01 自动恢复 | 第一代断于 PeerEof。绑定未监听时观察到失败分支。bob 心跳往返，恢复监听。C 确认一次 500 毫秒退避执行 | 无第二次显式 connect，第二代收到 JOINED 和新 ECHO |
| CR2-02 显式恢复 | 第二代禁用重试后 Reset。监听开放一秒无接入。撤监听显式建连，ConnectFailed 后再次显式请求 | 失败期间没有建立或断开通知。第三代重新绑定并实收 |
| CR2-03 退避中停 | 第三代启用重试后 PeerEof。失败处理退栈，跨线程 tryStop 接纳，C 屏障核实仍在退避窗口 | 恢复监听，bob 进展，继续观察一秒无接入或新计时回调。再授权建连，第四代往返成功 |
| CR2-04 交接中停 | 第四代 Reset。在首因回调中核实原连接尚未移除，先请求替换，再立即停止 | 原连接消失，开放监听一秒无第五代。bob 正常主动断开，C 释放，再由 M 排空 |

每代 alice 的第一条 ECHO 正常实收，第二条已在 L 处理，完整回复到达中继，C 只收到长度头的两个字节。切断前先让上游 EOF，M 验证旧绑定离线、预算及弱引用回落。C 在断开回调撤销请求并销毁期限捕获和残帧，首因回调随后到达。每次新登录均为 Created，五次绑定、十二条命令、十七次单播和十八个网关静稳点逐项核对。这里的断线终态不能推导服务端未执行。没有自动重放。

## 失败证据与局限

TcpClient 公开观察者只报告终端失败。自动重试时，C 上唯一在建连的是 alice。使用公开 Logger 同步观察 Connector 错误分支，随后在 C 的下一轮核对计数。关闭连接超时。应用帧期限若触发会立即判退。C 没有其他定时任务，因此可用公开 TimersDrained 的一次实际执行和第二代实收验证重试。第三代停止后不允许再有执行。离线行的 `receipt_timers=0` 仅表示旧请求期限已释放，此时仍可能存在连接尝试或退避。

Windows 的 ConnectEx 完成错误进入失败分支后再次读取 SO_ERROR，样本均为 0。Linux 样本为 111。两者均保留原始 stderr 字节，检查失败分支与终端回调，不根据单个数值推断连接是否成功。另两次 Reset 的首因分别携带 Windows 10054、Linux 104。当前观察依赖 Connector 的诊断文案，若日志格式变化需要同步更新测试。停止观察为有界窗口。进程等待上限三十秒，JUnit 还核对有限的实测时长，给进程启动和回收留出余量。

## 只读复审与反例

同一独立子代理在设计、实现与回放阶段只读复审。主工作区负责编译、运行及归档。复审认可 CR2 合同。

| 发现 | 处置与反证 |
|---|---|
| 恢复监听后再断言旧客户端离线可能误退 | 离线及计数检查移至恢复之前。允许失败记录与弱引用检查交错。若协调者在 listen 返回后被抢占，允许 C 先打印退避，仍要求新上游接入记录晚于恢复监听记录 |
| 同时在线的两个源端口可被篡改成相同值，ECHO 的发送记录可移到中继回执之后 | 旧版回放确实放行两个反例，现核对 bob 仍在线时的上游端口互异。alice 经协调者同步投递的 ECHO 必须先发送再由 N 读取。保留直连与 JOIN 的合法跨线程交错 |
| 只核对摘要会漏掉内容自相矛盾的归档 | [回放器](../../tools/verify_gateway_recovery.py)逐事件核对。[反例](../../tests/ci/test_gateway_recovery.py)覆盖更新摘要后的空诊断、重复日志改换行、时间矛盾、错误归属和遗漏终态。最终每组首轮均判退 77 个事件反例与 10 个归档反例 |
| 停止观察可能无法发现真实复活 | 在 Linux 输出目录单独编译去掉跨线程 stop 的变异消费者。第三代恢复监听后出现额外退避执行和新接入，进程按预期判退。变异未写入项目源码 |

两端原二进制都拒绝未知的 `--cr2`。开发中 Windows 一次增量构建只重编了 Recovery.cpp。Ninja 的中文包含前缀解析异常，两个对象的依赖计数均为 0，新旧 Client.h 定义混用触发断言。该目录未用于正式验收。正式 GW 驱动每组复制白名单源码至新临时目录并从指定安装包全量编译。新增反例时的失败日志也单独保留，最终使用修订后的回放器重验全部六组。

## 验证记录

| 项目 | Windows IOCP | WSL2 Linux epoll |
|---|---:|---:|
| 默认 Release CTest | 141/141 | 141/141 |
| Release 安装消费者、原 GW | 2/2，23/23 | 2/2，23/23 |
| Release CR1、CR2 各自独立进程 | 30/30，30/30 | 30/30，30/30 |
| Debug 安装消费者、原 GW | 2/2，23/23 | 2/2，23/23 |
| Debug CR1、CR2 各自独立进程 | 5/5，5/5 | 5/5，5/5 |
| OL1 三秒窗口数 | 12 | 10 |
| OL2 两轮生命周期、换代、迟到 | 8、4、4 | 8、4、4 |
| OL3 阶段、临时连接 | 5、16 | 5、16 |
| OL1、OL2、OL3 反例 | 22、34、43 | 22、34、43 |
| OL4 与 OL4.1 离线检查 | 通过 | 通过 |

Windows 使用 MSVC 19.52.37032，WSL2 Ubuntu 22.04 使用 GCC 14.3。默认套件复用 CR0 构建目录，增量确认后重新运行。独立消费者使用新构建的测试关闭安装包。每组核对原 GW 清单及可执行文件，CR1、CR2 的二进制摘要一致，Release 另与 OL 短测比对。WSL2 Ubuntu 24.04 使用 GCC 13.3，Debug 安装包与消费者共同启用消毒器，ASan/UBSan 开启泄漏检测与 TSan 分别运行 CR2 各 10/10 通过，使用 `-fno-pie` 和 `-no-pie`。

仓库检查 40/40 通过。NS5 同线基线的 34 个稳定头指纹、头文件及目标清单无变化。历史与同线比较结果同 CR1 及 OL6 归档一致。未验证跨版本 ABI。

## 复跑与归档

在 C++23、Ninja、CMake 和 Python 可用的环境中，对每种配置使用新的构建和证据目录。Windows 在 VS 开发环境将 `python3` 换为 `py -3`。

```sh
cmake -S . -B producer -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build producer --parallel 4
cmake --install producer --prefix "$PWD/prefix"
python3 -B tools/run_gateway_consumer.py --prefix "$PWD/prefix" --evidence-dir "$PWD/gateway" --generator Ninja --client-rounds 30 --recovery-rounds 30
python3 -B tests/ci/test_gateway_recovery.py "$PWD/gateway/recovery"
```

Debug 同时更改构建配置并给驱动传 `--config Debug --client-rounds 5 --recovery-rounds 5`。两个轮次参数默认各为 1。没有向 GW 清单注册第 24 项。

本地 `out/cr2/` 的 `summary.json` 列出工作区指纹、配置、执行结果和二进制摘要，`review.html` 可离线查看。Release 见 `{win,linux}/gateway/recovery/`，Debug 见 `{win-debug,linux-debug}/gateway-final/recovery/`，消毒器见 `{ASAN_UBSAN,TSAN}/checked/`。各组保留清单、逐轮标准输出和错误流、JUnit 与 verified.json。最终回放记录在常规组 recovery 的上级目录或消毒器 checked 内的 replay.log。另见 `linux/mutation/missing-stop.log` 及 `verified-guards/checks.log`。

CR2 仅覆盖受控回环、先离线再登录及有界停止。后续 CR3 建议单独验证旧绑定尚在时的换代与迟到消息隔离。本轮未启动 CR3 或 HP0，未推送、合并或触发远端 CI。
