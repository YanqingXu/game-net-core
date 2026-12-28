# OL2 玩家流动与会话换代

[OL0 矩阵](ol0-online-lifecycle.md)要求每端至少 1,000 次临时连接生命周期和 500 次成功换代。沿用 [OL1](ol1-continuous-gateway.md) 的独立安装包消费者、真实回环 TCP、管理循环 M、逻辑循环 L 和两个网络线程。每端运行一个进程，只启动一次服务器。Alice 和 Bob 保持原连接、绑定、线程及连续接收序号。OL2 按完成的轮次验收，OL1 的 600 秒门槛单独验证。

## 一轮如何计数

每轮使用相同玩家名 `guest`，依次建立 A、B、C、D 四条真实 TCP 连接。外部协调者独立编码请求，在原套接字核对长度、完整载荷和顺序。M 记录绑定，网络线程记录发送接纳。三个观察点分别验收。临时连接全部退出、资源回落且常驻玩家正常收发后，本轮才计入结果。

| 阶段 | 操作与证据 |
|---|---|
| 处理中换代 | A 建立新会话并发送带轮号的 HOLD。L 已进入处理器后用本轮独立的测试暂停点暂留。Alice 的心跳在此时进入真实逻辑队列。M 分别对 B、C 完成绑定，两个对端各收到自己的登录帧。两次均须实际返回 Rebound，复用同一会话，传输不同且代际递增 |
| 撤销与迟到 | 协调者直接释放 L。A 返回的旧结果由 LogicLoop 在输出前丢弃一次。Alice 收到该次心跳回复。A、B 读到关闭且无额外帧。网络断开回调的实际顺序不限。M 只延迟应用层离线通知，实收两个断开后按 B、A 顺序执行原传输的心跳和离线操作，结果均为 false。每次都复查 C 的双索引、端点和代际。C 用新请求验证仍能收发 |
| 空闲或正常退出 | 第 1、26、51 等轮让 C 静默。每隔至少 250 ms 给两名常驻玩家各发一次心跳，共 20 对。M 在刷新前用真实单调时钟检查过期，只有 C 能过期，距最后一次活动至少 5 秒。再次扫描为零。其余轮由 C 关闭写半部，服务端确认 PeerEof，对端核对 EOF |
| 同名新会话 | C 已退出且两个索引已撤销，D 以同名登录。必须创建新会话，旧会话弱引用已过期。D 收到所发编号请求的完整回复后，通过 SO_LINGER 执行中止式关闭。网络 owner 的 closeInfo 必须报告 Reset。逐轮核对 D 的错误码与独立诊断记录，Windows 为 10054，Linux 为 104。保留预期重置日志，缺失、额外或不匹配的诊断均失败 |
| 恢复与清理 | Alice、Bob 各自收到普通回复，再分别收到同一个编号广播。按 OL0 检查两名在线者的原绑定、空队列、分帧余量、各级输出及广播预算。逐项核查四条临时传输的索引消失、连接与端点弱引用过期、两次定时器捕获和两份会话释放。清除已结算临时记录，保留常驻玩家和累计计数 |

A 和 B 的旧传输各独立结算。M 在调用 authenticate 前复制原始 SessionBinding，新代生效后旧能力必须立即失效。延迟记录只持有不可变绑定。网络 owner 提交断开原因值，M 立即移除连接状态。L 的暂停点每轮新建且有超时，协调者直接解除，不持有网关锁。M 和网络 owner 不等待 L。发生意外关闭、投递失败、绑定错误或预算残留时本次验证失败。

[网关](../../tests/cmake/gateway_install_consumer/Gateway.cpp)和[流动检查](../../tests/cmake/gateway_install_consumer/Churn.cpp)只保留两名常驻和一轮的证据。每轮最多四份临时传输记录、两份延迟绑定、两个定时器弱引用、两个会话弱引用及一个广播进度。每个资源静稳点只剩两名常驻。磁盘存放完整日志。最后一次排空时仅这两条连接在场，三个观察者必须得到同一个 Drained 结果，强关数为零，网络线程均已退出。

## 正式门槛与反向验证

| 每端指标 | 250 轮预期 |
|---|---:|
| 临时连接完成退出，不含两名常驻 | 1,000 |
| 实际换代 / 迟到通知 | 500 / 500 |
| 执行中撤销的旧结果 | 250 |
| C 真实空闲过期 / 正常 EOF | 10 / 240 |
| D 重置 | 250 |
| 逻辑命令 / 常驻心跳 | 2,400 / 900 |
| 广播 / 广播实收 | 250 / 500 |

[驱动](../../tools/run_gateway_endurance.py)检查 Release 配置和原 23 项清单，记录子进程 PID、独立时长及运行前后二进制摘要。[复核器](../../tools/verify_gateway_churn.py)每次最多读取一轮 2,048 条记录和一条重置诊断。按实际绑定及 owner 复算命令、收发字节、每个对端的回执流、过期和清理顺序。完整心跳对及轮末检查点之间最长允许 5 秒。收到全部回执后仍需等待写完成。不允许更换进程、丢失记录、跨运行拼接或用短测替代正式门槛。

按 [OL1 构建说明](ol1-continuous-gateway.md) 使用当前源码及独立 Release 安装前缀。证据目录须为新目录。

```sh
python tools/run_gateway_endurance.py --build-dir out/ol1-local/gateway --churn-rounds 250 --evidence-dir out/ol2-local/formal
python tools/verify_gateway_churn.py --evidence-dir out/ol2-local/formal
```

Release 安装包消费者入口另跑两轮，覆盖一次空闲和一次正常 EOF，再执行[错误样本检查](../../tests/ci/test_gateway_churn.py)。该短测与原 GW 场景、OL1 三秒短测分别存档。

```sh
python tools/run_gateway_consumer.py --prefix out/gw1-local/prefix --generator Ninja --evidence-dir out/ol2-local/gw
python tests/ci/test_gateway_churn.py out/ol2-local/gw/churn-smoke
```

这里只验证逐轮流动、代际一致性和逻辑资源回收。慢读及同线程过载隔离由 OL3 验证，进程资源趋势归 OL4，多玩家长时间混合运行归 OL5。HP0 继续暂停。
