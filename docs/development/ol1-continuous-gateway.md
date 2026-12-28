# OL1 单实例持续在线验收

从 [OL0 矩阵](ol0-online-lifecycle.md) 的在线回落检查出发，沿用 [GW1 安装包消费者](gw1-gateway-consumer.md)。一个进程只启动一次 TcpServer，M 管理循环、L 逻辑循环以及两个网络线程贯穿全部窗口。两条真实回环 TCP 连接各占一个网络线程。常驻玩家在最终排空前不允许重连、重新绑定或换线程。只使用现有六个安装目标，测试协议和驱动均不导出。HP0 保持暂停。

## 窗口契约

1. 先完成两个 JOIN，请求和回复使用独立的长度分帧编码。首次静稳检查核对真实连接、会话、代际及四个不同线程标识。此后开始计时，登录和最终排空耗时不计入进程内 600 秒。
2. [外部协调者](../../tests/cmake/gateway_install_consumer/main.cpp)在上一个完整窗口后等待 250 ms。Alice 和 Bob 依次发送带窗口号的 PING，再各发送一次编号请求。每条回复都由原连接按长度、载荷和顺序逐字节核对。
3. [网关](../../tests/cmake/gateway_install_consumer/Gateway.cpp)在 M 使用真实单调时钟。命令先扫过期期限，再刷新原传输的活动时间。PING 额外核查会话的活动时间等于本次刷新值。空闲期限为 5 秒，过期后不能靠下一次心跳掩盖中断。
4. Alice 发起一条编号广播。两条连接分别核对完整帧。M 必须等到两项目标均已成功发送、两条发送通知均已处理、预留已经归还才结算。进度完成可能早于投递到 M 的通知，只有外部协调者可以限时重查。消息交给 TCP 和对端读到该帧是两份独立证据。
5. 所有资源满足下表后才结束窗口。两次完成之间不得超过 5 秒。越过总时长仍需完成最后一个窗口。只排空一次，两个对端确认 EOF 并关闭写半部，三个观察者得到同一个 Drained 结果。强关数为零，工作线程全部退出。

每个完整窗口有 2 次显式心跳、2 次普通请求、1 次双目标广播，共 5 条逻辑命令、4 条单播回复和 2 条广播实收。每名玩家在窗口 n 结束时的实收序号为 `3n+1`，包含初次登录回复。一次进程的登录总数始终为 2。

## 观察器如何保持有界

| 对象 | 运行上限与检查 |
|---|---|
| 连接、端点、玩家名、owner 和弱引用 | 每类仅两名常驻玩家，第三条传输直接判失败。逐窗比对监听端口、线程标识、原会话、传输和代际，不按玩家名重定向 |
| 分帧记录 | 持续模式只保留每条活动连接的当前余量。原短场景的批次历史和续调表不追加，逐窗检查为空 |
| 广播进度 | 同时最多一个进度对象。两端实收后检查原始调度数、成功数和每目标累计序号。全部任务和字节回落后释放对象，只累加已结算次数 |
| 静稳点 | 活动接纳、连接和会话各为 2，命令提交和输出相符。待绑定帧、分帧余量、队列条数和字节、绑定定时器、广播预留和各级待发字节为 0。保留常驻空闲期限和线程 |
| 证据 | 原始记录持续写到磁盘，写入错误判失败。[复核器](../../tools/verify_gateway_online.py)逐窗读取，每段至多 256 条事件，每行至多 512 个字符。禁止缺失、矛盾、跨窗口拼接和多余终态 |

GW 短场景仍保留完整历史供末尾核账。固定两名玩家的上限只用于 OL1。引入动态玩家时需按原传输及时移除条目，并保留未完成工作的原绑定。此处尚未验证高频换代、同线程争用、进程内存长期趋势或生产容量。

## 构建和复现

按 [GW1](gw1-gateway-consumer.md) 创建当前源码的独立 Release 安装前缀。示例使用 Ninja，在仓库根目录执行。构建目录需位于独立工程内或独立输出目录。每次使用新的证据目录。

```sh
cmake -S tests/cmake/gateway_install_consumer -B out/ol1-local/gateway -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$PWD/out/gw1-local/prefix"
cmake --build out/ol1-local/gateway --parallel 2
python tools/run_gateway_endurance.py --build-dir out/ol1-local/gateway --online-seconds 600 --evidence-dir out/ol1-local/continuous
python tools/verify_gateway_online.py --evidence-dir out/ol1-local/continuous
```

[驱动](../../tools/run_gateway_endurance.py)先核查 Release 配置、23 项 CTest 清单、命令及二进制摘要。每次执行以启动时间、PID、二进制摘要和独立目录关联。监督进程以单调时钟独立计时，运行后再次检查二进制。复核时读取 `inventory.json`、`start.json`、`online.log` 和 `verified.json`，比对日志 SHA-256、首尾 PID、逐窗记录、清理结果与两组时长。未生成完整结果文件的运行不能算通过。

### 持续集成和反向验证

```sh
python tools/run_gateway_consumer.py --prefix out/gw1-local/prefix --generator Ninja --evidence-dir out/ol1-local/gw
python tests/ci/test_gateway_online.py out/ol1-local/gw/online-smoke
```

Release 消费者先独立跑完 23 项 GW 场景，再用同一份可执行文件另跑 3 秒 `online-smoke`。在内存中对短报告做[反向验证](../../tests/ci/test_gateway_online.py)，覆盖进程变化、窗口重启与漏记、线程或绑定变化、历史记录残留、缺失心跳、处理和目标终态、重复或错序回执、时长、资源残留及截断。原始日志不修改。短报告只能通过显式 `--smoke` 复核，不计入正式 10 分钟。原 GW5 的 `--rounds` 和 `--seconds` 模式单独运行，分别验证独立进程和反复重建。
