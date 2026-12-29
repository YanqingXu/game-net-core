# CR0 客户端断线恢复与会话一致性

[专项收口记录](../reviews/cr-closeout.md)按下表汇总 CR0 至 CR6.3、独立终审发现的边界及修订候选证据。各阶段评审保留当时的执行状态。

起点为 [OL6 合入点 7a78d52e](https://github.com/YanqingXu/game-net-core/commit/7a78d52ee41a065a4ae18b5008c6daad9fb97bec)，目录树 `7a9d5d23747d71a21ff266968e8006e84ac8f3f4`。沿用 [GW 独立安装包消费者](../../tests/cmake/gateway_install_consumer/CMakeLists.txt)、[GW2 换代](gw2-session-replacement.md)和 [OL0 静稳点](ol0-online-lifecycle.md)。CR0 只检验传输生命周期、原网关基线并定义恢复契约。[CR1 正常往返](cr1-tcp-client-gateway.md)、[CR2 异常断开与自动重连](cr2-client-recovery.md)、[CR3 会话换代与迟到消息隔离](cr3-session-isolation.md)、[CR4 集中重连与在线玩家隔离](cr4-reconnect-isolation.md)和 [CR5 网关重启与并发退出](cr5-gateway-restart.md)单独验收。[CR6 综合耐久](cr6-client-endurance.md)在同一进程内逐窗复用这五组场景，见[分配置验收结果](../reviews/cr6-client-endurance.md)。HP0 暂停。

## 现有边界

[TcpClient](../../intents/modules/tcp_client.intent.md) 协调一个 [Connector](../../intents/modules/connector.intent.md) 和至多一个 [TcpConnection](../../intents/modules/tcp_connection.intent.md)。[网关使用方](../../intents/usecases/game_server_pipeline_demo.intent.md)负责登录、命令与回执。继续使用 `find_package(GameNetCore CONFIG REQUIRED)` 和六个原导出目标。消费者只用安装头，不链接示例，不读取请求私有编号、后端探针或源树实现。保留原生 Peer 以控制收发、半关闭和重置。CR1 起增加真实客户端路径，分别报告。

| 身份 | 生效边界 | 不能据此推断 |
|---|---|---|
| Control 邮箱代次 | 信号接纳后替换，owner 取最新操作。拒绝保留先前请求 | 与直接 facade 之间没有按外部调用时间排列的全序 |
| facade 操作代次、连接请求号 | 已接纳操作决定当前意图。重复 connect 可共用请求，显式替换取得新号 | 同一请求可经历多次尝试和自动换连 |
| Connector 代次 | 发起新尝试的 start、stop、restart 推进。已连接时单独 start 不换代。退避重试沿用同代。旧回调只退自己的资源 | 数字 fd、尝试序号都不能标识一条有效业务连接 |
| 客户端连接代次 | C 在每次建立回调分配，保存原连接弱引用和独立解码状态 | 连接建立不证明绑定，写完成不证明送达 |
| 服务端绑定 | M 记录网关实例、玩家与不可变 `(sessionId, transportId, generation)` | 只读 PlayerSession 视图可随换代改变，重启可复用数字 |
| 请求 | 客户端实例、连接代次、单调序号，另关联原网关实例和绑定 | 网关本地 requestId、玩家名、单独的序号都不能独立匹配迟到回复 |

## 恢复状态机

以下为消费者状态与可观测事件。连接尝试与退避是建连中的内部状态，TcpClient 没有逐次尝试的观察接口。通过直接 Connector 合同核对退避，网关场景按可见的建立、断开、终端失败和实收判断。

| 当前状态与事件 | 动作与下一状态 |
|---|---|
| 空闲，发起连接 | 检查 `tryConnect`。接纳后进入建连中，拒绝不建账。owner 内联可能同步失败或重入，先准备观察状态 |
| 建连中，尝试失败 | 可重试的错误在启用重试时由 Connector 定时退避，延迟倍增至上限。终端失败先释放当前请求，再通知失败原因，允许回调重入。未建立不计断连 |
| 已连接套接字交接失败 | 地址查询失败先关套接字，有效重试意图可以立即重启。构造或注册异常按所有权回滚，撤销临时发布及 IOCP 关联，释放本次请求再通知终端失败 |
| 建连中，建立成功 | 进入待绑定，创建新代、独立分帧器与绑定期限，只发本代 JOIN。旧残帧和待回复表不迁移 |
| 待绑定，收到本连接期望的 JOINED | 进入在线。M 独立验证绑定和双索引。超时、拒绝或撤销只关闭原连接，旧确认不得激活新代 |
| 在线，断开或显式替换 | 撤销本代投递权限并结算未决项。断开通知、首因回调、内部移除依次发生。移除前可重入请求替换，重复请求合并，较新 stop/disconnect 可撤销 |
| 原连接移除 | 优先启动仍有效的显式替换。否则连接意图有效且开启 retry 时立即 restart，重置初始退避。新尝试失败才等待。无恢复权限则回空闲 |
| 任意状态，业务退出或被取代 | 进入停止中，封住新请求与自动登录。按同一控制入口撤销连接意图。活动连接用 disconnect 优雅关闭，超限时对原连接强关。等待明确终态与资源回收后才到已停止 |

直接 `connection->shutdown()/forceClose()` 发布首因，未撤销客户端恢复意图。`tryStop()` 停止尝试和重试，保留已建立连接。`tryDisableRetry()` 改变后续决策，不能代替取消已安排的尝试。同账号移交先撤旧客户端的恢复权限，避免两个客户端相互顶号。TCP 断开本身不能说明玩家被替换。跨实例恢复策略由调用方明确决定。

直接使用 Connector 时，`RetryScheduled` 在注册定时器前同步通知。观察者仍可停止、换代或禁用这次重试。注册后禁用只影响下一次决策。若失败观察者请求退出，取消仍要清理，后续既不重试也不再发 `TerminalFailure`。IOCP 以实际消费取消完成包为清理边界。

## 线程、所有权与可重入点

依据[线程规则](../../rules/thread_affinity_rules.md)、[所有权](../../rules/ownership_rules.md)和[测试规则](../../rules/testing_rules.md)。

`TcpClientControl::available()` 只观察邮箱与目标是否仍在。循环退出后目标仍可能存活。以每次操作的返回值为准，`QueueFull` 表示本次未接纳，`Shutdown` 表示准入已关闭，`OwnerUnavailable` 表示目标已不可用。`Accepted` 允许合并或被新操作取代。

| 执行域 | 资源与清理 | 跨线程与重入 |
|---|---|---|
| 协调者 | 持有线程包装、控制句柄、值快照和限时门。先封生产者，最后回收线程 | 只有协调者等待。需要顺序的命令走同一入口。句柄不保活客户端，销毁后返回 OwnerUnavailable |
| 客户端循环 C | 在 C 构造、设置回调和析构客户端。C 独占解码、计时、请求表和代次。循环寿命覆盖所有对象 | 外线程持有有效对象时可经 typed facade 投递，普通队列可满。Control 使用原生命周期节点，通知合并，解锁后执行。已接纳清理不再走外部准入。退出不再建连 |
| C 的网络资源 | Connector 持有连接中套接字、注册、超时和退避票。交接入口立即由 Socket 托管，构造成功后转给连接。失败回滚并释放准入 | stop、换代和完成在 C 退役旧票。epoll 移除旧注册再复用。IOCP 取消仍须消费完成包，旧代也要归还存储，不能据取消返回值释放 |
| C 的回调 | 客户端持有当前连接至移除。上层只跨轮保留弱目标及原代次。回调发起关闭后重新核对权限，析构延后到回调退栈 | 建立、消息、断开、首因、终端失败均可重入。已复制的写完成可能迟到或因队满被丢弃。不得跨线程借用 Buffer，也不能由连接存活推断客户端仍在 |
| 网关 N、M、L | 两个 N 分别独占连接与分帧，M 独占服务器、会话、索引、期限和路由，L 持有已取出批次 | N→M 传拥有数据的值，M→L 携原绑定，L 在处理及输出前、M 在消费时、N 在发送前重验。广播按原目标结算。不得在 owner 上等待别的循环 |

## 请求终态与旧会话隔离

- 逐层记录提交、接纳、执行、输出、TCP 发送接纳和原客户端实收。控制操作允许合并或被取代，不逐次许诺建连回调。SessionManager 的异步 post 如已接纳且注册了回调，恰有一次终态。拒绝项立即归还预留，不等待回调。
- 客户端只在在线且容量足够时为请求保留有限槽位与期限，发送遭拒立即回滚。已接纳项按原身份至多移除一次。先摘表并退役定时器，再通知上层。完整窗口满足 **接纳数 = 匹配实收 + 超时 + 断线 + 被取代 + 停止取消**，各集合互斥，未决为零。重复、错代或撤销后的回调另记丢弃，不能二次结算。广播按目标独立核账。
- TCP 已接纳的字节不可追回。失联、超时和撤销都可能留下未知的服务端执行结果。禁止自动重放未确认操作，不承诺业务恰好一次。正常路径逐字节核对原连接实收。反向验证须有实际迟到事件、明确拒绝原因和新代正向进展。
- [SessionManager](../../src/game_session/SessionManager.cc) 对已下线后重登给出 Created，同端点重认证给出 Existing，允许新端点替换在线玩家时给出 Rebound。三者均有新绑定代次。拒绝新登录时不得接管旧绑定。复制原绑定，核对 `tracked() && isCurrent()` 和原 transport。未跟踪绑定的 `isCurrent()` 可为真。旧 offline、heartbeat 仅按 transport 查找，同端点刷新和跨实例重用必须先由使用方校验原代和实例。
- [网关](../../tests/cmake/gateway_install_consumer/Gateway.cpp) 的 JOINED 只有玩家名。CR1 用可回显载荷携带客户端代次和序号，按实收和 M 侧记录关联，不改协议。每代销毁分帧余量、继续解析任务、绑定与心跳期限和请求捕获。窗口内分别核对 C 的在途数、弱引用、待发字节和 OL0 静稳点。停服另核对 C 清理、网关排空、服务器结果与各线程退出。

## CR0–CR6 双端验收矩阵

各阶段在 Windows IOCP 和 Linux epoll 分开留存配置、源码状态、事件、JUnit、判定及反例。表中后续负载为设计门槛，执行前冻结上限、时长和超时，不能用缩短运行补足缺测。

| 阶段 | 初始状态与事件顺序 | 必须观察到的结果 |
|---|---|---|
| CR0 生命周期契约与专项设计 | 真实回环强制新旧代交接，分别在退避、连接中、控制已接纳和封口后停止。双端执行默认套件、原安装消费者、23 项网关和源码 API 复核 | 下表定向回归各重复 30 次。原故障有反例。旧票、旧连接和节点可释放，无排空异常，网关清单不变 |
| CR1 真实 TcpClient 游戏网关最小闭环 | 复用 Scenario 的 M、L、双 N，另设 C。两名真实客户端各完成 JOIN、心跳、编号请求及同一广播，再主动关客户端 | C 与 M/L/N 分离，实际连接覆盖双 N。每代先确认再收发，完整帧逐字节匹配，双索引和实收对齐。退至零在线后 Drained。不能套用 Peer 收 FIN 仍保持写半边的等待断言 |
| CR2 异常断开与自动重连 | 控制对端 EOF、重置、监听暂缺及恢复。分别启用自动、禁用后显式重连，在退避和交接中停止 | 至少一次确证的失败再恢复。每个新代重新绑定并收到新回复，旧请求只结算一次。停止后无复活，健康玩家继续通信 |
| CR3 会话换代与迟到消息隔离 | 叠加 A→B→C 顶替、先下线再登和同端点刷新。在队列、处理、M、N、客户端解码或计时处扣留旧事件，逆序释放 | 分清 Created、Rebound、Existing。旧响应、广播、离线、心跳及超时各有去向。复用序号也不能错配。C 与无关玩家成功往返，旧连接及捕获回落 |
| CR4 集中重连与在线玩家隔离 | 保持双 N 常驻，协调者同时释放多名临时客户端，叠加队列拒绝、慢读与重复换代，再复压 | 按实际 transport 与绑定匹配，允许两 N 通知乱序。预登记重试、连接、队列和输出上限，压力中两名常驻均有实收，解除后达到原静稳点 |
| CR5 网关重启与并发退出 | 旧实例停服，同址重启。分别让连接、绑定、在途请求和退避与外线程停止、重复退出、owner quit 交叠 | 实例号隔离重用数字，只有授权客户端重新绑定。停服、客户端和请求终态分开核对。无互等、回调越权、残留定时器或未退休 IOCP 操作 |
| CR6 综合耐久与正式验收 | 同一候选双端 Debug/Release、Linux 消毒器，Release 每端 50 轮短场景和至少一小时连续混合窗口，包含计划内网关重启。注入错代、重复、遗漏及因果倒置记录 | 逐窗核对全部终态、实收与业务隔离，观察器有界，比较同负载资源趋势。反例全部判退。独立复审、API、获授权后的远端 CI 与证据归档单列，不替代发布或性能门 |

## CR0 直接回归

收口补充两项封口约束。断开回调即使嵌套于控制节点，三种公开控制仍受外部准入限制。IOCP 取消完成包出队后、直接消费前，重复停止或换代必须保留清理观察者。核对内核计数、旧代持有者释放与新代是否仍获准启动。原矩阵各项覆盖和门限保持不变。

| 测试文件 | 可控顺序与断言 |
|---|---|
| [test_connector_retry_stop.cpp](../../tests/contract/connector/test_connector_retry_stop.cpp) | 绑定未监听端口，观察退避后在下一轮 start、停止或释放最后持有者。区分回调内禁用和注册后禁用。另验先 quit 再 stop、首次轮询前触发超时并分别继续或退出。检查定时器、对象与 IOCP 完成资源释放 |
| [test_tcp_client_control_lifetime.cpp](../../tests/contract/tcp_client/test_tcp_client_control_lifetime.cpp) | 固定住 owner 分派，跨线程接纳清理，封口后重投并验证拒绝。以首因和排空后节点计数区分丢失与执行。另验排队建连、重复准入和退出 |
| [test_tcp_client_close_reason.cpp](../../tests/contract/tcp_client/test_tcp_client_close_reason.cpp) | 实际关闭旧对端，分别观察自动恢复和显式重入。第二条连接上拒绝旧连接操作、收到新字节，再检查首因、回调顺序和释放 |
| [Gateway.cpp](../../tests/cmake/gateway_install_consumer/Gateway.cpp) 和 [Churn.cpp](../../tests/cmake/gateway_install_consumer/Churn.cpp) | GW2 六处交接、带换代停服和 OL2 逆序离线时，用区别于现值的时间重放旧心跳。要求返回失败，新会话活动时间、绑定和双索引保持不变 |

原有 [关闭中重连](../../tests/contract/tcp_client/test_tcp_client_reconnect_during_close.cpp)、[Connector 线程合同](../../tests/contract/connector/test_connector_thread_contract.cpp)、[连接完成包清算](../../tests/contract/tcp_connection/test_tcp_connection_completion_drain.cpp)及 [ConnectEx 退出](../../tests/integration/tcp/test_iocp_accept_connect_quit_completion_drain.cpp)继续独立执行。复核结果见 [CR0 评审](../reviews/cr0-client-recovery.md)。
