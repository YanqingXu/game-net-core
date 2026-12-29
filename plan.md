# game-net-core 执行计划：HP0–HP8、callback RPC 与可选 TLS

## CR0–CR6.3 本地收口与合入准备

以 [CR0 验收矩阵](docs/development/cr0-client-recovery.md)为准。[收口终审](docs/reviews/cr-closeout.md)集中记录历史失败、收口修复和最终候选的独立验证。实际 CI 消费入口和启用阶段存储的小时级负载分别执行。远端验证、推送与合入留待授权，HP0 暂停。下列各阶段保留当时的判定。

## CR6.3 Linux TSan 混合短测 RSS 复验

按[驻留归因契约](docs/development/cr63-tsan-rss.md)分开测量应用阶段存储、TSan shadow 和元数据合计以及其他页。独立安装消费者逐字节验证大帧，保留两轮 4 MiB 慢读与真实重连。按原 128 MiB 门限复验十次 TSan 混合短测和双端 Release 正式耐久。[评审记录](docs/reviews/cr63-tsan-rss.md)保留原始失败和分组结论。HP0 继续暂停。

## CR6.2 Windows 额外线程与私有页复验

按[线程归因契约](docs/development/cr62-windows-origins.md)校准额外线程入口，按代核对存续时间。用常驻、延后和纯休眠进程对照，将线程增减与默认堆所在区的变化分开记录。阶段存储、原门限和双端独立消费者保持不变。[复验记录](docs/reviews/cr62-windows-origins.md)分列正式结果、插桩运行和未通过的证据。HP0 继续暂停。

## CR6.1 资源增长归因与复验

按[归因契约](docs/development/cr61-resource-attribution.md)分开验证 Windows 私有页与线程身份、Linux 堆映射与分配器留存。减少重复编码，在独立安装包消费者内按临时场景核销存储，保留全部原始资源读数。启用阶段存储的候选已在 Windows IOCP 和 Linux epoll 按原 CR6 门限完成一小时实测并通过本地验收。[本轮评审](docs/reviews/cr61-resource-attribution.md)区分诊断、修复候选与原始失败。HP0 保持暂停。

## CR6 综合耐久与正式验收

原 CR6 默认配置维持不放行。Windows 的 Private Bytes 和 Linux 的 RSS 未通过预登记资源门限。CR6.1 至 CR6.3 已按同位置采样归因并另行复验，保留所有原始失败。

[CR6 耐久契约](docs/development/cr6-client-endurance.md)让两个真实 TcpClient 连续在线。每窗在同一进程内重新执行 CR1 至 CR5，逐窗核对恢复、换代、同址重启和并发退出。每端 50 轮短测与一小时实测分别留档。[CR6 评审](docs/reviews/cr6-client-endurance.md)按实测配置分别记录功能、资源与本地验收结论。远端 CI 和合入待授权，HP0 暂停。

## CR5 网关重启与并发退出

[CR5 退出契约](docs/development/cr5-gateway-restart.md)在原安装消费者增加 `--cr5`。旧网关完整退出后同址重建，只有重新授权的客户端恢复登录。复用相同数字标识和内容，验证旧消息隔离。连接中、退避中、登录中及等待业务回复时，分别核对跨线程停止、重复退出和循环退休。[CR5 评审](docs/reviews/cr5-gateway-restart.md)记录双端验证、反例及独立复审。

## CR4 集中重连与在线玩家隔离

[CR4 压力契约](docs/development/cr4-reconnect-isolation.md)在原安装消费者增加 `--cr4`。六个真实客户端同批重连，两个网络线程各保留一名常驻玩家。每轮叠加慢读、按条数与字节数拒绝、两次顶替及拒绝后的新代往返，退回原静稳点后再复压。[CR4 评审](docs/reviews/cr4-reconnect-isolation.md)记录双端结果、反证及只读复核。

## CR3 会话换代与迟到消息隔离

[CR3 会话隔离契约](docs/development/cr3-session-isolation.md)在原安装消费者增加 `--cr3`。真实客户端依次顶替、原端点刷新、下线重登。复用序号时，核验被扣留的旧响应、广播、离线、心跳和超时逐项退役，常驻玩家继续往返。[CR3 评审](docs/reviews/cr3-session-isolation.md)记录双端与独立复审结果。

## CR2 异常断开与自动重连

[CR2 恢复契约](docs/development/cr2-client-recovery.md)在同一个独立消费者增加 `--cr2`。一名玩家直连驻留，另一名经回环中继经历四代真实连接，覆盖 EOF、重置、失败后自动与显式重连、退避及交接停止。[CR2 评审](docs/reviews/cr2-client-recovery.md)记录双端实收、断线终态、反例和独立复审。

## CR1 真实 TcpClient 游戏网关最小闭环

[独立安装消费者](docs/development/cr1-tcp-client-gateway.md)沿用原 23 项 GW 及 OL 短测，单列两名真实客户端的登录、心跳、编号请求、广播实收和主动退出。核对五个循环的归属、原绑定、完整帧和零在线后的排空。[CR1 评审](docs/reviews/cr1-tcp-client-gateway.md)记录双端结果与复跑入口。HP0 暂停。

## CR0 客户端断线恢复与会话一致性

从 OL6 合入点 `7a78d52e` 开始。[CR0–CR6 验收矩阵](docs/development/cr0-client-recovery.md)分开记录连接请求、传输代次、网关绑定和请求终态。CR0 处理退出时控制接纳、重试与超时回收，验证换连和旧心跳隔离。沿用 GW/OL 独立安装消费者，真实 TcpClient 登录与请求闭环留给 CR1。见[本地评审](docs/reviews/cr0-client-recovery.md)。HP0 暂停。

## OL5.1 Windows 私有页归因

[Windows 私有页与双端复验](docs/development/ol51-windows-pages.md)沿用原阈值。Windows 独立消费者开启加入阶段有界复用、WSL2 Linux 使用原分配路径，最终源码各通过一小时实测和 50 轮短场景。允许进入 OL6 候选复审，保留默认堆波动和 Linux 早期 RSS 失败作为复审项。HP0 暂停。

## OL5 单实例持续在线综合耐久

[耐久验收](docs/development/ol5-single-instance-soak.md)固定 8 名常驻、32 名并发临时玩家和 100 个实测窗口。按同阶段检查资源趋势，完整运行、正常排空及资源验收分别核对。首次 Windows 资源趋势失败转入 OL5.1。HP0 暂停。

## OL4.1 Windows 内存归因与复验

[归因与复验](docs/development/ol41-windows-memory.md)核对发送块分配与释放、接收存储峰值和私有页回落。维持 OL4 原始阈值，双端未插桩安装包消费者各通过两组独立的 12 窗口复验。OL4 开发验收通过，下一阶段为 OL5 综合耐久。HP0 保持暂停。

## OL4 持续在线资源回落与内存稳定性

[资源验收](docs/development/ol4-resource-stability.md)以独立的同构建校准冻结基线。单实例预热后重复五阶段同负载窗口，核对逻辑资源、观测器高水位、进程句柄或文件描述符及内存趋势。原始复核中 Linux 通过，Windows 的增长判定进入 OL4.1。OL5 再扩大常驻集合并延长运行时间。HP0 保持暂停。

## OL3 持续在线背压与过载隔离

[过载验收](docs/development/ol3-overload-isolation.md)保留同一服务器、工作线程、两名常驻和各级上限。两端分别重复慢读同线程与跨线程、逻辑条数与字节满载、广播部分拒绝及集中到期。每个阶段均核对压力期间的真实回执和缓解后的资源回落。进程资源趋势进入 OL4。HP0 保持暂停。

## OL2 玩家流动与会话换代一致性

[流动验收](docs/development/ol2-session-churn.md)在同一实例保留两名常驻玩家。每端 250 轮真实 TCP 换代，逐轮核对执行中撤销、逆序迟到通知、空闲过期、正常 EOF 和重置，检查 1,000 条临时传输回收与 500 次成功换代。过载隔离进入 OL3。HP0 保持暂停。

## OL1 单实例持续在线最小闭环

[持续运行验收](docs/development/ol1-continuous-gateway.md)沿用 GW1 独立安装包消费者。两名玩家分属两个网络线程，逐窗验证心跳、单播、广播、原绑定及在线资源回落。观测器保留两名常驻玩家和至多一个未结算广播。两端 Release 各连续运行 600 秒，短测与原 23 项单列。动态玩家换代进入 OL2。HP0 保持暂停。

## OL0 持续在线生命周期契约与专项设计

从 GW6 合入点 `b338727` 出发。[OL0–OL6 矩阵](docs/development/ol0-online-lifecycle.md)区分在线回落、停服清零和单实例连续运行。OL0 在现有安装包消费者内验证绑定取消、空闲回收、换代广播和继续服务，保留 23 项清单。OL1 起单独实现有界的持续在线驱动。HP0 继续暂停。

## GW5 游戏网关综合稳定性与合入前验收

[验收步骤](docs/development/gw5-acceptance.md)覆盖 GW5-01 和 GW5-02。按同一候选提交复核双端 Debug、Release 和 Linux 消毒器，分别执行 50 轮完整回归与单进程 30 分钟混合运行。逐项校验回执身份、换代、终态、资源清算和反向对照。合入建议以独立复审、API 和实际远端 CI 为准。HP0 保持暂停。

## GW4 并发停服与资源收敛

[八项停服回归](docs/development/gw4-concurrent-shutdown.md)覆盖 GW4-01 至 GW4-04。分别核对排空、期限强关、立即升级、回调停服及析构中断，验证换代和慢读交叠时各层资源释放。后续 GW5 在同一候选提交上做跨平台综合回归、长时间混合运行和证据复核。HP0 保持暂停。

## GW3 背压与过载隔离

[五项过载回归](docs/development/gw3-backpressure.md)覆盖 GW3-01 至 GW3-04。按连接、逻辑队列、广播和跨线程投递分别验证压力触发、健康连接进展、拒绝归因与恢复清理。HP0 保持暂停。

## GW2 玩家重连与会话换代一致性

[六项换代回归](docs/development/gw2-session-replacement.md)覆盖 GW2-01 至 GW2-03。继续使用 GW1 安装包消费者，分别核对旧命令、处理中的结果、迟到离线和广播目标的撤销。HP0 保持暂停。

## GW1 真实 TCP 游戏网关最小闭环

[独立安装包消费者](docs/development/gw1-gateway-consumer.md)覆盖 GW1-01 至 GW1-04。两端 Release 工作流保留四个原始场景、默认套件与原安装包检查。此阶段使用受控的本地回环场景，未引入生产网关接口。HP0 保持暂停。

## GW0 游戏网关生命周期与端到端验收设计

以 NS8 合入点 `4da3cfb` 为起点，先核对[停服结果契约](intents/modules/graceful_shutdown.intent.md)和[管线使用方约束](intents/usecases/game_server_pipeline_demo.intent.md)，再按[调用链与验收矩阵](docs/development/gw0-gateway-lifecycle.md)推进。GW0 仅收尾停服观察者与定时器回归并确定后续验收方式。独立安装包消费者从 GW1 开始。HP0 保持暂停。

## 2026-12-01 网络核心工程检查点

恢复时先读[本阶段交接](docs/development/2026-12-01-network-core-checkpoint.md)，再核对所在分支和远端 main。此次以 #45 合入点为基准，按“回调批次零进展清算 → TCP 真实消费者 → 原生性能复算”验收。交接中列有各项结果、原件和下一次启动的条件。

## KCP-C3：上层会话与广播集成验证（2026-11-17 用户授权）

复用已有 API，以真实 IPv4/IPv6 KCP 端点连接独立网络、管理与逻辑 owner。
先在 kcp_endpoint、player_session、logic_loop、broadcast intent 及线程/所有权/
测试规则约束换代、重入、跨域 owned 数据和关闭清算，再由
tests/integration/kcp/test_kcp_game_layers.cpp 验证。覆盖同端点刷新后旧计划/旧任务、
重绑后的迟到 offline、排队及 handler 期间的逻辑代际撤销、pending/task/byte/
normal queue 拒绝、健康 owner 进度和饱和 shutdown。修复广播计划丢失绑定凭证的问题，
在 dispatch 与 owner send 前重验，保留预算、回调、结果与公共签名。
分开记录本地接纳、协议终结和远端消息；退出各层归零。KCP 清单为 143、专项十项，
默认仍为 133；完成五平台/sanitizer 路线、全量 Clang TSan 与分配探针、两类各 20k
fuzz、独立互通、ON/OFF 消费者及现有 UDP/TLS/WS/WSS/RPC/HP1 回归。
证据保留真实 dirty 状态与原始哈希；提交、推送并创建 PR 附完整验证结果，不自动合并或发布。

## KCP-C2：端点适配与双端示例（2026-11-16 用户授权）

先落实 intents/modules/kcp_endpoint.intent.md，再添加独立可选 GameNet::kcp_transport，
通过弱状态 KcpSession 适配既有 TransportEndpoint，不改变 KCP/Core/UDP/transport
公共契约和依赖。身份取唯一 peer id，owner-only send/close、跨线程生命周期关闭、
原因映射、首因保持、换代隔离和退出零残留先由合同约束。双端示例显式配置地址/conv，
使用真实消息应答及有界 ACK 服务窗口，经 stopped 后退出。补齐 Windows/Linux、
五条 sanitizer 路线、完整 142 项 Clang TSan、20k 协议/会话 fuzz、独立互通、
安装 ON/OFF 边界和已有回归；本轮不作生产、性能或发布推广。

## Clang TSan 全量 CI 门禁（2026-11-16 用户授权）

在 KCP 工作流新增独立 Linux Clang 18 TSan 任务，保留原 GCC 覆盖。PR 与
main push 都执行 UDP/KCP ON、TLS/WS OFF 的完整 141 项测试，不按标签筛选。
独立分配探针验证原子访问退出 0、真实堆竞争报告并退出 66，保留 custom-new/
malloc 栈；探针不注册到 CTest，不改变清单数量，不使用 sanitizer suppression。
归档源码/运行身份、工具链、命令、JUnit、共享运行库与符号、诊断和文件哈希，
执行独立证据复核及拒绝假通过的合同。本轮不扩展 KCP-C2、API 或发布范围。
该 CI 切片已完成并合入；后续独立授权的 KCP-C2 增加一项端点合同后，完整清单为 142。

## KCP-C1：可选、有界标准 KCP（2026-11-13 用户授权）

先重写 active KCP intent 和线程/所有权/测试规则，标准 KCP 固定上游
b1a7a2101dcbb96017681a500d6b82bbe5a88766，保留原始源码与 MIT 许可并核对哈希。
默认 OFF 的 GameNet::kcp 显式要求 UDP ON，只依赖 Core/UDP；现有 API 和
无 OpenSSL 边界不变。C1 不增加 TransportEndpoint 适配或自定义线格式。

上游审计确认 ACK 队列不受窗口约束、分配失败存在 abort/空指针路径、send
可能部分接纳、output 返回值不改变重传推进。采用固定会话 arena、预分配 ACK、
整包预检、全片段发送预算和私有 C++ 编译异常边界；耗尽直接丢弃会话 arena。
UDP 输出拒绝按链路丢包交给重传，不堆第二个队列。限制会话、conv 历史、
消息/字节、分片/窗口/ACK、全局内存、每轮工作和发送寿命。

显式地址/新 conv + UDP 本地 generation 隔离旧 handle/迟到完成。owner-only
协议操作；跨线程关闭先封口、生命周期通道清算。用户回调退出 KCP 后执行，
允许重入/释放；ACK 提交先于回调和后续关闭，每个接纳发送恰好一次本地终结。
closed/stopped 等到底层 native 完成，零 pending/预算/任务/定时器残留。

合同先于实现：engine unit、transport contract、真实双族压力 integration；独立
原版 KCP peer 经有界故障代理覆盖丢数据/ACK、乱序、重复、延迟，补充背压恢复、
公平性和换代。Windows/Linux Release、Windows ASan、Linux ASan/UBSan/TSan、
协议与状态 fuzz 各 20k、安装 ON/OFF 消费者及全部既有回归通过后提交 PR。
保留冻结提交、完整清单与原始日志；本任务不合并、不发布、不改已发布资产。

集成回归发现 UDP-C2 分批扫描中已访问槽的新关闭可被合并信号掩盖；增加 dirty
标记跨完整扫描保留清算债务及确定性合同，UDP 公共 API 和依赖保持不变。

## UDP-C2：有界 peer/session 与 TransportEndpoint（2026-11-13 用户授权）

先更新 active UDP/endpoint intent、线程/所有权/测试规则，再添加默认 OFF 的
GameNet::udp 内的 UdpPeerServer/UdpPeer。UdpSocket 与 Core API 保持不变，udp 仍只
引用并链接 Core，无 OpenSSL/KCP/transport 依赖。独立可选组合组件 GameNet::udp_transport
的 UdpTransportEndpoint 适配现有接口；只请求 udp 的消费者不加载此组件。
显式 openPeer，不从任意来源报文自动建立会话。
owner 管理固定上限的槽、地址索引、generation、队列、轮转调度与空闲定时器。
UDP-C2 各 server 间唯一非零 session id + 槽 generation 隔离旧 handle/任务/完成；地址不是认证身份，
无 wire generation 的 UDP 旧报文不能与同地址新会话报文区分，不声称认证或重放防护。

每 peer/全局 packet+byte 预算包含 native in-flight；空包仍占 packet 槽。单一共享 native
输出按 peer 轮转，不堆叠第二个无界队列；普通有界 owner post 驱动数据，生命周期信号
仅处理 stop/close/quit。拒绝零保留，已接纳输出恰好一次本地 Sent/Cancelled/Error，
关闭先封口，queued 取消而已提交输出等待真实完成，closed 在本代零 pending 后一次触发。
跨线程 requestClose 与 server stop 使用预注册生命周期通道，不受普通队列饱和影响。
回调可重入、抛出或释放外部引用，旧代完成只结算旧代；stop 等底层 IOCP terminal 清算。
空闲扫描和取消分批有界，关闭中的 peer 继续占容量直到结算。端点弱观察 server，
现有 TransportEndpoint API 不变，UDP close 仅有本地语义。

合同先于实现：tests/contract/udp/test_udp_peer.cpp，真实压力/换代
tests/integration/udp/test_udp_peer_stress.cpp，共享有界序列执行器与
tests/fuzz/udp/fuzz_udp_peer.cpp。独立 Python peer 验证双族、未知来源、空包/截断、
显式换代和退出清算。Windows/Linux Release、Windows ASan、Linux ASan/UBSan/TSan、
20,000-unit 状态 fuzz、ON/OFF 安装使用方和现有 CI/TLS/WS/WSS/RPC/HP1 回归通过后
提交 PR；保留精确提交、JUnit、命令、原始日志、种子、单位数和哈希。无自动合并/发布。

## WSS 关闭互操作定位与回归加固（2026-11-13 用户授权）

先扩展 WSS/TLS intent 与验证合同，再补充非安装互操作诊断。保留现有 API、默认开关、
Core/WS/OpenSSL 依赖边界和严格 Close(1000)/close_notify 断言。Windows PR/main 两次
独立客户端关闭码失败的原始证据继续保留；重跑成功不是根因修复。

客户端逐代记录发送/接收 Close 帧、关闭码/原因、SSL/接收异常及运行时版本；服务端以
连接身份记录 WS/TLS/TCP 关闭顺序、预算、alert 和终结结果。诊断有界且仅在测试工具中。
用可控制的输入分段及关闭/断连/close_notify 顺序建立可复现用例，确认失败所在层后
修复，并保留修复前失败、修复后通过的针对性合同。owner、回调重入、持有关系、
已接纳输出的清算和恰好一次终结继续由现有合同约束，不增加旁路关闭或静默成功。

完成 Windows/Linux Release、Windows ASan、Linux ASan/UBSan/TSan、多轮独立 WSS
互操作、默认依赖隔离及现有 WS/RPC/HP1 fuzz 回归后提交 PR；不自动合并或发布。

根因检查点：诊断提交 `00f8cee` 的托管 ASan 第 100 代捕获客户端 1006 与即时读取
TimeoutError，服务端 WS Close 已接纳/加密。真实 TLS 记录头屏障在 Windows/Linux
确定性重现 CPython 阻塞读缓存负 timeout、另一线程切换为正 timeout 后被误判超时。
独立 peer 改为 pinned websockets asyncio 单 owner；仍严格检查 Close(1000, done)，
每路线三轮、每轮八代完整关闭，加 stdlib 完整关闭和显式省略 close_notify 的截断反例。
库 API、生产实现和依赖方向保持不变。根因与合同见 docs/development/wss_close_interop.md。

## UDP-C1：有界 UDP 传输与最小服务端（2026-11-12 用户授权）

先重写 UDP active intent 和线程/所有权/测试规则，再实现默认关闭的独立
GameNet::udp 与 echo server。原 Core 公开 API 和 TCP/TLS/WS 依赖边界不变。
owner 管理 fd/Channel/operation；跨线程 send/stop 用有界数量/字节接纳和生命周期
通知，拒绝零保留。已接纳输出恰好一次 Sent/Cancelled/Error；停止封口并等待 IOCP
terminal completion 后清算至零，只报告一次 stopped。
覆盖 IPv4/IPv6、零长度、截断恢复、收发预算、队列饱和、重入/异常/释放、停止/quit/
取消、突发拒绝恢复、公平性和多代反复启停。Windows 使用 WSARecvFrom/WSASendTo
与 IOCP；Linux 使用 recvmsg/sendto/epoll。独立 Python UDP peer 双族互操作。
完成 Windows/Linux、三组 sanitizer、ON/OFF 安装使用方及现有 CI/fuzz 回归后提交
PR；不自动合并或发布。KCP、PMTU/raw ICMP 后续独立授权。


## WS-C3：会话状态序列 fuzz 与 WS/WSS 压力回归（2026-11-12 用户授权）

保持既有 API、wire、默认开关和 OpenSSL 依赖边界。先扩展 WS/WSS intent 与规则，
在现有三项 WS 和两项 WSS 合同中执行固定状态语料及真实压力回归，不增加安装 API。
新增非安装 gamenet_fuzz_websocket_session，复用真实 owner EventLoop 上的有界动作
执行器；测试 transport 只控制 readiness/admission/终结，不替代真实 TLS 验证。

动作覆盖 start/Upgrade/分段输入、帧/分片/控制帧交错、send 拒绝/恢复、close/down/
abort/abandon、调度拒绝、同步终结回入、回调递归输入/异常/释放与换代。独立输出和
回调账本逐步核对未接纳零保留、control/transport 字节守恒、上限、终结至多一次、
关闭后无消息回调；终局清算到零并排空 accepted continuation，旧代弱引用最终释放。
deadline 保持长且不由 fuzz 壁钟驱动；真实超时继续由已有合同验证。

真实 TcpServer/TcpClient 的 WS/WSS 压力回归每代必须实际触发发送拒绝，恢复读取后
验证已接纳数据和新 probe 成功。交替执行完整分层关闭与带已接纳输出的突发断连，
清算 WS/TLS/TCP 残留；新代上重放旧代已关闭 handle/callback，不能影响新连接，
所有终结计数、数据身份、预算和弱引用收敛后再结束。WSS 使用真实认证 TLS。

Windows IOCP/Linux epoll、三组 sanitizer、独立 ws/wss 互操作、协议与状态两个有界
WS fuzz 以及 RPC/HP1 回归通过后提交 PR；保留原始语料、命令、日志、种子、次数、
哈希和精确提交。短压力只作正确性证据，不替代 HP0/容量/耐久门；不自动合并或发布。

## WS-C2：可选 TLS（WSS）传输适配（2026-11-12 用户授权）

先扩展 native WebSocket intent 和所有权/线程/测试规则，再引入窄的 owner-local
WebSocketTransport。保留 WebSocketSession::create(TcpConnection) 和现有 ws 用法；
GameNet::websocket 只依赖 Core。独立 provisional GameNet::websocket_tls 仅在
GAMENET_ENABLE_WEBSOCKET 与 GAMENET_ENABLE_TLS 同时开启时构建、单独导出发现。
Core/WS-only 消费者在双 ON 安装中仍不加载 OpenSSL，任一 OFF 均无 WSS 表面。

WebSocketTlsSession 组合真实 TlsStream 和服务端 WebSocketSession。TLS-ready 之后
才开始有限 HTTP Upgrade，101 明文输出接纳后才允许应用 ready；所有 WS wire 都经过
TLS，无明文回退。每层预算保留，发送拒绝不追加应用队列。WS Close 后才提交 TLS
shutdown，close_notify 后再委托 TCP 关闭；分别保留 WS/TLS 错误，任一层失败不能
报告整体 Graceful。TLS EOF 先排空已接收密文，WS 再有界排空已解密完整帧，最后一次
closed 清算。上下文释放、重入、超时、断连、调度拒绝和 abandonment 均无所有权环。

交付真实证书 CA/名称/过期拒绝、TLS/Upgrade/Close/close_notify 超时、双层背压恢复、
控制输出、分层关闭、零输入/分片/控制/明文/密文残留和恰好一次终结合同及最小 WSS
互操作测试服务端（非安装）。Windows IOCP/Linux epoll、ASan/UBSan/TSan、独立 websockets WSS 互操作、
默认/单 ON/双 ON 安装消费者和现有 WS/RPC/HP1 fuzz 回归验证后提交 PR；不自动合并、
发布或修改既有 tag/资产。不扩展通用 HTTP、WS 客户端、mTLS、压缩或子协议。

## WS-C1：有界 WebSocket 协议层与最小服务端（2026-11-12 用户授权）

重写 native active WebSocket intent，先确定 owner、所有权、回调重入、输入/输出预算和
终结合同，再实现独立 provisional GameNet::websocket，默认关闭且不依赖 OpenSSL。
使用有限 HTTP/1.1 Upgrade 解析和现有 TcpServer 组合 session/echo server；通用 HTTP
及 WSS 后续独立推进，stable Core、RPC wire、HP0 与已发布资产不变。

覆盖严格握手/头上限/超时、掩码与规范长度、分片重组及控制帧穿插、严格 UTF-8、
Ping/Pong、关闭码与 close 握手。应用发送沿用 TCP 有界接纳；必需控制输出用有限队列
及单一重试，饱和显式失败。关闭封口、已收帧有界续跑、断连、重入/释放与调度拒绝都
必须清算到零残留，并恰好一次终结。拒绝 HTTP 请求不得升级到应用回调。

Windows IOCP/Linux epoll、ASan/UBSan/TSan、独立 websockets 互操作、有界协议 fuzz、
默认 OFF/安装消费者隔离全部验证后提交 PR。本阶段不自动合并或发布。

## RPC-C3：协议 fuzz 与会话状态验证（2026-11-12 用户授权）

保持 RPC wire、公开 API、TCP 用法和可选 TLS/OFF 依赖边界。先扩展 intent 与验证合同，
再增加非安装的 RpcCodec 和 RpcChannel libFuzzer 目标。Codec 使用独立字段合法性
判据与 canonical round-trip；状态序列使用独立调用账本，覆盖接纳/拒绝、重复/迟到响应、
取消、畸形/分片输入、deferred reply、重入、关闭/断连与有界 continuation 清算。
逐步核对已接纳调用恰好一次本地终结、拒绝零回调、计数/字节上限和最终零 pending/inbound。

所有状态归真实 EventLoop owner，测试 transport 只控制 admission，不模拟网络收益。
复用现有注册合同运行固定种子/动作语料；fuzz 使用同一有界执行器并保留原始输入、
执行次数、日志和精确提交。长 deadline 保持 fuzz 可重复；真实超时仍由已有合同执行。

TCP/TLS 集成增加连续重连压力回归：每代独立 channel/session，发送突发必须实际触发
拒绝，恢复读取后完成已接纳请求并成功探测；取消和带 pending 断连交替发生，旧 reply
不可到达新连接，每代零计数/字节残留且弱引用最终释放。TLS 必须真实握手后接纳。
短压力回归只作为开发正确性证据，不替代 HP0、100k 容量或 1h/3h endurance 门。

Windows IOCP/Linux epoll、ASan/UBSan/TSan、真实 OpenSSL ON/OFF 消费者以及两个有界
RPC fuzz 目标全部验证后提交 PR；不自动合并、发布或修改 v0.3.1 tag/资产。

## RPC-C2：可选 TLS 传输适配与集成验证（2026-11-11 用户授权）

新增窄的 owner-local `RpcTransport` 边界；保留 `RpcChannel::create(TcpConnection)`
和原 TCP 回调接法。RPC 不依赖 OpenSSL。默认关闭的 TLS 构建可提供独立 provisional
`GameNet::rpc_tls` / `RpcTlsSession`，仅显式请求该组件才加载 TLS/OpenSSL 依赖。
不激活旧 ConnectionTransport 设计，不改变 stable Core API、RPC wire 或 HP0 推广门。

先更新 intent、线程/所有权/终结合同，再实现与测试。TLS 会话归连接 EventLoop，
握手前 call 返回 NotReady、id=0，不保留 callback/timer/pending 槽；证书拒绝和握手
超时保留 TLS 原因。已接纳请求沿用超时、取消、pending 上限和恰好一次本地完成。
所有 RPC wire 必须进入 TlsStream，发送拒绝不建立额外队列；接受后失败和断连必须清算。

TLS 终结后先封口新请求，再通过同一有界 owner executor 排空已接收 RPC 帧的续跑，
最后清算剩余 pending 并报告会话 closed。延后清算只保留已拥有的数据与生命周期租约，
调度拒绝显式终结。TLS 回调 bridge 持有 channel、弱观察 TLS，无所有权环；TCP-down
清空 context 时已接收 TLS/RPC 数据仍能完成有界清算。显式 shutdown/abort 先关闭 RPC，
再驱动 TLS；owner 退出前关闭会话。回调可重入并释放调用方引用，清理先于唯一 closed。

交付：兼容 TCP 回归、真实 OpenSSL 合同、真实 TCP 和独立 OpenSSL peer 集成，覆盖
握手成功后接纳、CA/名称/过期拒绝、握手/请求超时、取消、背压、断连、关闭、回调重入
和零 pending 清算。Windows IOCP/Linux epoll 以及 ASan/UBSan/TSan 验证、ON/OFF 安装
消费者隔离全部通过后提交 PR。该功能不引入重试、mTLS、凭据热更新或发行版。

## TLS-C1：可选 OpenSSL TLS（2026-11-11 用户授权）

在 RPC-C1 已合入并完成 main CI 后，启动独立 provisional `GameNet::tls`。
默认关闭 `GAMENET_ENABLE_TLS`，ON 时发现 OpenSSL 并单独安装/导出组件；OFF 的
Core 包和消费者不需要 OpenSSL。采用有界 BIO pair 在现有 TCP/epoll/IOCP 之上
组合 TLS，保持 SSL/BIO/回调归连接 owner；TLS-ready 与 TCP-up 分开。

先激活 native TLS intent，补齐规则和合同，再实现证书链与 DNS/IP 校验、非阻塞
握手、WANT_READ/WANT_WRITE、读暂停/恢复、有界明文/密文背压、关闭封口与
close_notify 双向清算。TLS 读暂停只停止明文交付，持续密文超限显式关闭；不是新增
Core socket 读开关。握手和优雅关闭均有超时，EOF 无 close_notify 不得标为成功。
配置、所有权、回调重入、计时器拒绝与关闭结果必须可检验。

交付 Windows IOCP/Linux epoll 的真实 OpenSSL 合同、真实 TCP 集成、sanitizer、
独立安装消费者及默认 OFF 隔离验证，通过后提交 PR。此功能授权独立于 HP0 性能推广，
不激活旧 ConnectionTransport、不接入协程/WebSocket/RPC 自动升级、不创建发行版。

## RPC-C1：最小 callback RPC（2026-11-11 用户授权）

新增独立功能里程碑，允许在 HP0 fixed-lab 尚未关闭时实现 provisional
`GameNet::rpc`。这是新功能授权，不是历史 M7 的共享协议推广，也不改变 HP0
对快路径优化的性能推广门。先更新 active intent、owner/ownership/重入规则与合同，
再实现和验证。首版为 RpcCodec + 每连接 RpcChannel，以现有 TcpServer/TcpClient
组合；真实 TCP 示例与测试覆盖请求/响应、超时、取消、断连、pending 数量/字节上限、
恰好一次本地完成、服务端延迟回复及关闭清算。所有运行时状态归连接 owner，跨线程
通过现有 bounded executor；不增加 Reactor 线程或修改稳定 Core API。

交付：独立 provisional 安装组件、用法文档、Windows IOCP/Linux epoll 及 sanitizer
验证，验证完成后提交 PR。实现与 HP1 草稿独立，HP 性能切片不并行扩大。
RPC-C1 自身不扩展协程、HTTP/WebSocket、UDP/KCP、Lua、服务发现或自动重试。
后续可选 TLS 的独立授权见 TLS-C1。

计划重制日期：2026-08-25

当前执行更新：2026-11-11；v0.3.1 已发布，HP1 补充差分 fuzz 和可选 TCP 借用接收器。
HP0 本机 Windows 与 WSL Ubuntu 24.04 执行仍以 DEFER 收束；预研 weekly 持续运行。

长期方向：`goal.md`

性能设计输入：`docs/high-performance.md`、`docs/high-performance2.md`

当前治理基线：`202bf9f993575d144c4c440a3972dd80733da0a7`

## 1. 总结与当前前沿

- M1–M11、IOE-X1–X15 均已关闭；历史细节继续由 `assessment.md`、
  `docs/migration_status.md` 和证据账本保存，不再占用本计划主体。
- 新的唯一 Core 推广主线为 HP0–HP8：先建立成本账本，再依次优化 framing、跨域
  mailbox、epoll 分发、发送/广播、预算与调度、内存局部性，最后条件性验证协程和
  高级 backend。
- stable v0.3 Core 保持源兼容；协议、传输、逻辑等 provisional 表面允许兼容新增。
  所有快路径先在 provisional/source-private 层验证。
- 同时只允许一个 Core 实现切片；HP0 fixed-lab 和其他 benchmark/lab 证据任务可以
  并行。HP0 未关闭期间，该实现切片可以是下述受控实验性预研，但不得成为默认路径或
  推广结论。每个切片遵循
  `intent -> rules -> contracts -> implementation -> exact-commit evidence`。

### 1.1 HP0 未关闭期间的实验性预研授权

HP0 仍是唯一性能推广与集成前沿。为避免固定硬件排期阻塞设计验证，允许 HP1–HP8
开展标记为 `EXPERIMENTAL-PRESTUDY` 的受控预研；该标签不是里程碑状态，不改变任何
HP 切片的 `planned -> contract-ready -> implemented -> verified -> integrated` 状态。

允许范围：

- 可先行编写 intent/invariant、threading/ownership/re-entry/shutdown 规则、失败合同、
  benchmark adapter 和设计比较；
- 同一时间至多一个 HP1–HP8 实现原型，可与 HP0 fixed-lab 证据执行并行；
- 原型只能存在于默认关闭、非安装、不导出的 lab/benchmark/source-private
  experimental target，不得链接进默认 production Core 数据路径；
- 可跨里程碑做设计或测量脚手架，但运行时原型必须列出并满足其实际技术依赖；缺失
  HP2 等前置能力时，不得以 mock 结果声称验证了 HP7/HP8 的组合收益；
- 运行时原型在实现前必须回答 owner、ownership、callback re-entry、cross-thread
  marshal、bounded admission 和 shutdown settlement，并指定会因回归而失败的测试文件；
- 预研只生成 development evidence，可输出 `KEEP-EXPERIMENTAL`、`REJECT` 或 `DEFER`。

禁止范围：

- 不得修改 stable/provisional 安装 API、public manifest、默认 recipe、生产 epoll/IOCP
  选择、发布资产或版本号；
- 不得替换 HP0 的 callback+mutex/current-path 基线，不得把 hosted、WSL、dirty、缩短
  负载或缺少 observer 的结果用于 5%/3% 推广判断；
- HP0 关闭前不得输出 `INTEGRATE`、切换默认路径、恢复 v1 发布线，或把预研完成计作
  HP1–HP8 里程碑完成；
- HP0 关闭后，候选必须按正式顺序重新进入对应切片，针对固定基线复测并通过全部推广
  门；预研代码和数据不自动继承验证资格。

## 2. 接口与架构边界

- 向 provisional `GameNet::protocol` 兼容新增：

  - `PacketView`：只借用调用方输入，不能保存、跨线程或跨 `co_await`；
  - `OwnedPacket`：move-only 所有权载体；由 `PacketView::retain()` 至多复制一次；
  - `FrameVisitResult`：包含状态、已消费字节、帧数和 continuation 标志；
  - `PacketFramer::visitFrames(span, visitor)`：使用既有帧数/字节预算，直接解析
    `TcpConnection::inputBuffer` 可读区；
  - 现有 `push()`、`encode()` 和错误语义全部保留，并与新接口做 differential
    contract。

- mailbox/outbox、EventLoop mailbox source、OutputSegmentChain、credit cache 和
  owner-local handle table 首先保持非安装、source-private。
- `GameCommandQueue` 继续作为兼容实现和对照基线，不直接替换成万能 MPMC 队列。
- HP4 通过性能门后，才对 stable `TcpConnection` 做独立兼容审查并兼容新增：

  ```cpp
  TcpSendResult trySendOwned(std::string&&);
  TcpSendResult trySendShared(std::shared_ptr<const std::string>);
  ```

  现有 `trySend(std::string_view)` 保持 borrowed/兼容路径；正常高频回包通过 owner
  outbox 回到连接 owner 后发送。
- 不增加公共 Runtime factory、公共 mailbox、公共 backend selector 或默认
  io_uring；HP 优化线不扩展到 HTTP、TLS、UDP/KCP、RPC、Lua、AOI 等模块。
  独立 RPC-C1 的 callback 功能授权见本文件开头。

## 3. 执行里程碑

### HP0：成本账本与固定性能实验室——未来推广门，本轮 DEFER 收束

状态：**基础设施已实现，exact-commit fixed-lab 证据 `DEFER`**。已建立 active intent、
预登记矩阵、suite target、`gamenet.hot_path_cost.v1` runner/validator、普通 CI 静态守卫
和双平台 self-hosted 手动工作流；`41ba8f4` 的本机 Windows/WSL 完整六场景十样本
development evidence 已完成，本轮资源执行以 `DEFER` 收束，不能关闭正式 HP0。

- 新建默认关闭、非安装的 hot-path benchmark，冻结
  `gamenet.hot_path_cost.v1` 数据格式。
- 覆盖 framing、NetworkLoop↔LogicShard、epoll readiness、发送、广播、连接容量和
  关闭恢复。
- 记录 cycles/instructions/LLC misses、allocations、copied bytes、syscalls、wakeup、
  generic post、handoff、P50/P99/P999、queue age、RSS、过载恢复和 shutdown
  convergence。
- 固定原生 Linux/epoll 和 Windows/IOCP runner、CPU affinity、频率策略、编译器及
  构建类型；WSL 只作开发证据。
- 为每个后续切片预登记主指标、护栏指标和场景，形成优化前 exact-commit baseline。

关闭门：benchmark schema/validator/CI guard 完整，当前 callback+mutex 路径完成基线，
所有样本可追溯到精确提交。

### HP1：零额外复制的 owner-local 解帧

预研状态：`KEEP-EXPERIMENTAL`（2026-08-25）。隔离 target 已完成 borrowed view、
move-only retain、差分合同和 Windows development benchmark；初始检查点尚缺 Linux/fuzz、真实
Profile A inputBuffer、fixed-lab 和 5%/3% 推广门。下述补充扩展开发验证，HP1 里程碑仍为 `planned`，默认
路径与安装 API 不变。预研实现槽已释放。

2026-11-11 功能补充：在 HP1 可选目标中加入真实 TCP 借用解帧接收器和可运行的 echo
入口。处理函数可请求停止当前批次，分片输入留在连接 Buffer，预算续跑经过有界 owner
队列。真实回环合同覆盖重入关闭、续跑拒绝和输入字节清算；正式 HP1 仍遵循 HP0 推广门。

2026-11-11 验证补强：增加 HP1 候选与 legacy 解帧器的逐调用差分 libFuzzer 入口，
覆盖任意分片、预算、非法输入和 reset 恢复。WSL Clang ASan/UBSan 本地两轮各
50,000 次通过，原有 HP1 合同与 legacy fuzz 回归通过；独立 CI 任务保留有界执行证据。
正式 HP1 继续等待 HP0、真实 Profile A 输入路径和固定实验室性能验证。

- 更新 active PacketFramer、Buffer、Profile A intent/rules，明确 `PacketView`
  生命周期和 callback re-entry 限制。
- `visitFrames` 直接读取调用方连续可读区；只在完整帧处理后返回消费长度，partial
  frame 留在输入 Buffer。
- owner-local handler 直接消费 view；跨域处理显式转换为 `OwnedPacket`。
- Profile A 和 framing benchmark 增加 legacy/candidate 双路径；只有通过性能门才切换
  默认 recipe。

关闭门：

- owner-local `allocations/frame = 0`、额外 payload copy 为 0、generic
  post/wakeup/handoff 为 0；
- partial/sticky/empty/oversized/budget/fault/reset 行为与旧 API 等价；
- `tests/contract/protocol/test_packet_framer_view.cpp`、现有 PacketFramer contracts 和
  fuzz 全部通过。

### HP2：SPSC typed mailbox 与 owner outbox

预研状态：`KEEP-EXPERIMENTAL`（2026-08-25）。默认关闭、非安装的 SPSC
mailbox/source/outbox 原型已通过 Release、focused ASan 和现有 Profile B 合同；10 次本地
development 样本的吞吐配对改善中位数为 26.60%，queue allocation/lock/generic post 为 0，
但 burst queue-age 中位数明显回退且缺少 HP0 fixed-load 双平台证据。因此 HP2 里程碑仍为
`planned`，`GameCommandQueue`、Profile B、EventLoop lanes 与默认/API 路径不变，预研槽已释放。

- 建立固定容量、原地构造、cache-line 隔离的 `SpscMailbox<T>`；支持 typed
  rejection、batch push/drain 和无静默丢弃的关闭清算。
- 每个 NetworkLoop→LogicShard 和 LogicShard→NetworkLoop 使用独立 SPSC；构造时按
  `producer × consumer × capacity` 核算总内存，超出 `maxMailboxBytes` 直接拒绝，不
  自动回退 MPSC/MPMC。
- 增加 source-private EventLoop mailbox source：预注册、generation-safe、无每消息
  queue node，仅 empty→non-empty 通知；它拥有独立有界阶段，不借用 control/lifecycle
  lane。
- Profile B 使用内部 `DataPlaneCommand<OwnedPacket>`，批量 drain，结果经 owner
  outbox 返回并重验 route generation；现有 `GameCommandQueue` 保留为基线。
- Profile B 通过后，再分别验证 C/D；不因实现复用而提升公共 Runtime API。

关闭门：

- payload copy ≤1、无每消息 queue allocation、每 burst 每方向最多一次 wakeup；
- QueueFull/Stopped/OwnerUnavailable 可区分，Accepted 工作全部处理或形成显式
  cancelled/discarded 终局；
- lost wakeup、wraparound、shutdown residue、route generation 和回调重入合同通过；
- `tests/contract/event_loop/test_event_loop_mailbox_source.cpp`、
  `tests/contract/runtime_model/test_spsc_mailbox.cpp`、现有 Network/Logic split contract
  通过；
- callback+SPSC 相对 callback+mutex 达到推广门。

### HP3：epoll O(1) readiness dispatch

预研状态：`DEFER`（2026-08-25）。默认关闭、非安装的 portable slot-token decoder 已
通过 Release/ASan 合同，10 次本地算法对照消除了 wait-side 哈希与线性 merge probe；但
当前 Windows 主机没有执行真实 Linux epoll 注册/wait、level-trigger、stale kernel token
与端到端尾延迟。因此 HP3 里程碑仍为 `planned`，生产 `EpollReadinessPort`、Linux 默认、
Channel/API 与 Windows IOCP 不变，预研槽已释放。

- 将 wait 热路径改为 slot arena：`slot index + generation` 写入
  `epoll_event.data.u64`。
- fd→slot 哈希只用于 register/update/cancel；wait 通过数组直接定位、generation 校验
  和 `lastBatchEpoch` O(1) 合并。
- slot 复用必须先换代；wakeup token、stale fd、兴趣变更和 active-batch
  invalidation 语义保持不变。
- 保持 `ReadinessRegistrationIdentity` 观察语义和 stable Core API 不变。

关闭门：

- wait 热路径无 `unordered_map` 查询和线性 notice 去重；
- slot reuse、fd reuse、重复 mask、remove/re-register、epoch wrap、wakeup 与 stale
  notice 合同通过；
- `tests/contract/io_engine/test_readiness_engine.cpp` 和新增 slot-arena contract 通过；
- 1K/10K/100K 连接、不同活跃比例下达到推广门；Windows 回归零语义变化。

### HP4：分段发送、所有权发送与广播 owner-direct

预研状态：`DEFER`。默认关闭、非安装的 fixed OutputSegmentChain 与 shared broadcast
owner-batch 模型已通过 focused Release/ASan 合同及 5 项生产回归。10 次本机测量中，
1 KiB payload 中位耗时回退 65.10%，16 KiB payload 中位改善 94.07%；两档均消除了模型
中的 25,600 次分配和拼接复制。由于尚未调用真实 writev/WSASend、缺少 syscall/completion
生命周期与 HP0 fixed-lab 证据，结论为 `DEFER`，而非集成。TcpConnection、
TransportEndpoint、BroadcastDispatcher、分层预算、安装 API 和默认路径保持不变，预研槽已释放。

- 内部建立有界 `OutputSegmentChain`，segment 持有 owned 或 immutable shared storage
  及 offset。
- Linux 使用 `writev/sendmsg`，Windows 使用多 `WSABUF` 的 `WSASend`；单次最多 16 段
  或 64 KiB。
- 队列为空时仍立即尝试 direct send；micro-batching 只合并当前 owner turn，不为凑
  批次等待下一轮。
- owner outbox 使用 owned send；广播 owner task 一次验证 owner/generation 后批量
  shared send，统计批量发布。
- 先以 source-private 路径验证；通过门后才按第 2 节签名增加 stable Core API，并更新
  API manifest/review。

关闭门：

- header/payload 不再为发送强制拼接；部分写保持顺序、offset 和精确 pending-byte
  核算；
- connection/loop/server/global hard limit 不超发，关闭后 segment/byte residue 为 0；
- 新增 owned/shared/segmented send contracts，并保持现有 IOCP segmented-write、
  output-memory 和真实广播集成测试通过。

### HP5：分片 credit 与多级背压降原子成本

预研状态：`KEEP-EXPERIMENTAL`。默认关闭的 owner-local lease 原型通过 Release/ASan
合同和 4 项现有 TCP/server/broadcast 预算回归。两档各 10 次、20 万消息本机模型中，
exact 四级链为 1,600,000 次 shared atomic mutation，candidate 为 4 次，中位耗时改善
92.87%/92.86%。该对照只有单 owner、立即释放且没有真实 TcpConnection/cache 争用、
公平性、Linux 或 HP0 fixed-lab 证据，因此仅保留实验实现；生产预算/admission 不变，
正式 HP5 仍为 planned，预研槽已释放。

- 为 fast path 增加 loop-local credit lease；连接 owner 使用本地记账，上级预算只在
  批量领取/归还时访问跨核 atomic。
- credit 采用保守预留，任何时刻 global、server、loop、connection hard limit 均不得
  超发。
- 公共跨线程 `trySend` 兼容路径继续使用原有精确 admission；mailbox/outbox 快路径
  进入 owner 后消费 credit。
- 停机、连接迁移失败、owner unavailable 和异常必须归还全部 credit。

关闭门：新增并发领取/回收、层级拒绝、关闭清算合同；现有 TCP/Broadcast
memory-budget contracts 全部通过；atomic operations/message 明确下降并达到推广门。

### HP6：自适应有界调度与内存局部性

预研判定：HP6-A 为 `DEFER`；HP6-B/C 为 `SKIPPED-BY-EVIDENCE`。HP6-A 的
Release/ASan 合同与 6 项既有 EventLoop/timer 回归通过；10 次合成模型把最大单轮成本
降低 85.16%，control/lifecycle 首次服务由 6.72/7.04 ms 降至 0.58/0.66 ms，但轮数
从 512 增至 6,554，planner 中位开销从 1,600 ns 增至 333,850 ns，最老 age 回退
0.186%。因为没有真实 callback/poll、P99/P999 或 HP0 fixed-load 证据，不能集成。
HP0 也未证明 pool 或热冷字段为热点，因此 B/C 不实现。生产 EventLoop/存储不变，
正式 HP6 仍为 planned，预研槽已释放。

- HP6-A：EventLoop 在既有数量上限外增加每阶段时间预算、backlog、oldest age 和
  weighted deficit；control/lifecycle 保留最低服务，任何阶段不得无限 drain，budget
  exhausted 后继续 `poll(0)`。
- HP6-B：只池化 HP0 证明为热点的 Packet block、Output segment 和 mailbox storage；
  per-loop pool 的跨线程归还通过有界 reclaim mailbox 回原 owner，并参与 final drain。
- HP6-C：根据 cache-miss/bytes-per-connection 证据拆分 TcpConnection 热冷字段；
  Connection/Channel pool 和 NUMA 策略仅在前述证据表明收益时实施。
- generic functor 队列仍服务低频控制/兼容 API，不为高频 packet 数据面使用。

关闭门：公平性、队列年龄、Timer/lifecycle 最低进度、pool exhaustion、remote reclaim、
shutdown zero-residue 合同通过；每项子优化独立测量，不把多个变化混入一个性能结论。

### HP7：条件性协程与高容量 Timer 实验

启动门判定：`SKIPPED-BY-EVIDENCE`。HP2 目前仅为 `KEEP-EXPERIMENTAL`，并未集成；
仓库当前范围内也不存在含两个以上真实异步等待点的 Session/RPC-like 流程。因此不创建
OwnerTask、ready queue、awaitable、HighVolumeTimerWheel 或任何安装/实验 runtime target。
现有 deferred async intents 已增加 supersession 记录：未来必须由 origin-owner bounded
ready queue 恢复、shutdown 终局化 accepted waiter、operation 独立于 frame，并禁止
PacketView 跨 suspend。正式 HP7 仍为 planned/skipped，生产代码与 API 零变化。

启动条件：HP2 已集成，且存在含两个以上真实异步等待点的 Session/RPC-like 流程。
否则记录 `SKIPPED-BY-EVIDENCE`。

- 先重写 deferred async/coroutine intents，修正 shutdown 不恢复、任意线程
  continuation 和通用 functor resume 等旧语义，再激活非安装实验 target。
- 实现 `OwnerTask<T>`、owner-local `CoroutineReadyQueue`、bounded remote resume
  mailbox、CancellationToken、asyncSleep 和 connection awaiters。
- 一个连接/Session 一个长生命周期 coroutine；禁止一包一 coroutine、广播内层
  coroutine 和固定 Tick 实体 coroutine。
- owner-local completion 只入 ready queue，在独立有界阶段批量 resume；跨线程
  resume 经 typed mailbox 返回 origin owner。
- Completion operation 独立于 coroutine frame；内核 terminal completion 前不得释放
  operation storage。
- `PacketView` 禁止跨 suspend；可挂起路径只能持有 `OwnedPacket`。
- 只有 ready queue、取消和 owner-return 语义通过后才考虑 `whenAll/whenAny`；父
  continuation 必须回 origin owner。
- 仅当并发 Timer 规模达到 10 万且现有 TimerQueue 成为已测热点时，增加独立
  `HighVolumeTimerWheel`；现有精确定时队列保留。

关闭门：

- frame allocation ≤1/connection、per-await allocation=0、arbitrary-thread resume=0、
  terminal waiter residue=0；
- 完成 callback+mutex、coroutine+mutex、callback+SPSC、coroutine+SPSC 四组同场景
  对照；
- coroutine+SPSC 满足推广门，否则保持非安装实验且相关公共 intents 继续 deferred。

### HP8：backend、构建 Profile 与最终推广审查

审查判定：backend 扩展与最终推广为 `DEFER` / `NO-RELEASE`。HP0 fixed-lab 未关闭，
HP1–HP6 均未集成生产用户态路径，因而不启动 io_uring multishot/provided-buffer/
registered-file/send-bundle/SQPOLL 实验，也不做失真的 backend 优胜结论。独立可交付项已
完成：`CMakePresets.json` 提供 PortableRelease、NativeTunedRelease、PGOGenerate/
PGORelease、Sanitizer、BenchmarkInstrumented；portable 明确关闭 host ISA tuning，
PGO 与 sanitizer 互斥；部署指南覆盖 affinity、NUMA、IRQ/RSS/RPS/XPS、socket buffer、
TCP_NODELAY 与受证据门约束的 SO_REUSEPORT。版本保持 0.3.0，不创建 tag/package/release。

- 在用户态数据路径完成后，重新比较 epoll、IOCP 和 io_uring 的相同
  Server/Client/Profile 场景。
- io_uring 的 multishot accept/recv、provided buffer、registered files、send bundle
  各自独立实验；SQPOLL 仅用于 DedicatedLowLatency 部署 Profile。
- 不因采用 io_uring 而推广；只在明确 Runtime Profile 上满足吞吐、尾延迟、CPU、内存
  和关闭门才扩大实验范围。
- 提供 `PortableRelease`、`NativeTunedRelease`、`PGORelease`、`Sanitizer`、
  `BenchmarkInstrumented` 构建 Profile；portable package 不默认使用 `-march=native`。
- 输出 CPU affinity、NUMA、IRQ/RSS/RPS/XPS、socket buffer、TCP_NODELAY 和可选
  SO_REUSEPORT 部署指南；SO_REUSEPORT 仍受现有 accept-topology 证据门控制。
- 完成 HP0 全矩阵复测和独立架构/API 审查后，再决定下一版本号；不创建空版本或提前
  承诺 v1。

## 4. 性能、测试与推广规则

- 普通 PR：Linux/Windows correctness、focused repeat、ASan/UBSan、TSan、fuzz、
  capacity、API/scope guards，并保留现有宽松灾难性回退门。
- 固定性能实验室：每个 revision/scenario 先 1 次不计入 warmup，再执行至少 10 个
  交错正式样本；保存原始样本、机器信息、命令、commit、二进制 hash 和
  `perf stat`/等价数据。
- 默认路径推广必须同时满足：

  - 预登记主指标中位数改善至少 5%，且 95% bootstrap 置信区间不跨越无改善；
  - 非目标吞吐、P99/P999、CPU、RSS、恢复和关闭指标回退不超过 3%；
  - 结构成本合同、生命周期、背压、owner、generation 和零残留全部通过。

- 未达到 5% 但 correctness 完整的实现标记 `KEEP-EXPERIMENTAL`；出现生命周期或核算
  失败则 `REJECT`；缺少硬件/场景证据则 `DEFER`，不得降低负载后宣称通过。
- 最终矩阵覆盖 32–16384 字节、1K/10K/100K 连接、0.1%–100% 活跃度、
  50%–overload，以及 ping-pong、单向吞吐、burst、churn、广播、慢客户端、fixed
  Tick、queued logic 和 shutdown/recovery。

## 5. 固定假设

- 高性能优先于 v1 发布准备；HP8 之前不恢复 v1 发布线。
- callback API 永久保留；协程是后置、条件性、非安装实验。
- 固定拓扑优先 SPSC；MPSC 只在 SPSC matrix 的实测内存或拓扑证据不合格后另立
  切片，MPMC 不作为默认方案。
- Linux 默认仍为 epoll，Windows 默认仍为 IOCP，io_uring 保持显式 opt-in。
- “高性能”以满足 P99/P999 SLO 时的持续负载、每消息成本和饱和恢复为准，不以单一
  Echo 峰值定义。

## 6. 状态与完成定义

任务状态统一为：

```text
planned -> contract-ready -> implemented -> verified -> integrated
```

每个 HP 切片必须明确输出 `INTEGRATE`、`KEEP-EXPERIMENTAL`、`REJECT`、`DEFER` 或
`SKIPPED-BY-EVIDENCE`，不得以“后续再决定”结束。

`integrated` 必须满足：

- 对应 intent 为 active，且 rules、实现和文档一致；
- owner、ownership、callback re-entry、cross-thread marshal 和 shutdown 均有明确答案；
- 具体 contract 在目标行为回归时会失败；
- focused、全量、双平台、sanitizer、API/scope guard 达到阶段门；
- 性能结论绑定同一精确提交并满足本计划的 5%/3% 推广规则；
- Accepted 工作、队列、operation、segment、credit、pool 和 retained storage 全部形成
  可观察终局并收敛至零残留；
- README、roadmap、migration status、assessment、plan 和 evidence ledger 描述同一
  当前事实。

## 7. 本轮执行收束与未来门禁

2026-10-13 的执行资源已明确为本机 Windows/IOCP 与 WSL Ubuntu 24.04/epoll。
发送/关闭顺序的代码修复与回归合同已完成：Windows Release 与 WSL Ubuntu 24.04/
GCC 13.3 Release 各 130/130，Windows 关闭/预算/IOCP 专项 ASan 10/10，Ubuntu 24.04 专项 ASan/UBSan
与 TSan 各 7/7；Python 工程合同 46/46、Windows/Ubuntu 24.04 的 HP0 行为测试各
17/17 均通过。随后干净 `41ba8f4` 的隔离检出已执行预研 runner 五条路线：Windows
Release/ASan 与 WSL Ubuntu 24.04 Release/ASan/TSan 各 7/7、无跳过。新增 weekly/manual
工作流在合入前首次 GitHub dispatch 返回 HTTP 404；该结果保留为初始历史证据。
早先 WSL Ubuntu 22.04/GNU 14.3 的预研 sanitizer 结果继续单独保留。

干净精确提交 `41ba8f4ebeda784ff2952b87e53b48310d4f053f` 的
[CI run 38336714098](https://github.com/YanqingXu/game-net-core/actions/runs/38336714098)
已通过 7/7。同提交在上述本机 Windows 与 Ubuntu 24.04 环境完成 HP0 原始六场景：
每场景一次不计入统计的 warmup 加十次交错 development 样本，10k 容量未缩减，
共保留 132 次原始子执行。两份 ledger 已独立验证，完整统计与身份见
[本次验证记录](docs/development/2026-10-13-graceful-drain-validation.md)。这些证据
绑定 `41ba8f4`，不自动覆盖后续文档提交；正式性能实验室仍未完成。

[PR #15](https://github.com/YanqingXu/game-net-core/pull/15) 已合入 `main` 的精确提交
`af01a814f758aa6b02fa1bfed95810d8495ed58e`。该提交的
[main CI 38341614323](https://github.com/YanqingXu/game-net-core/actions/runs/38341614323)
通过 7/7；七份 artifact digest 与六 producer 独立验证均通过。
[预研手动验证 38341836902](https://github.com/YanqingXu/game-net-core/actions/runs/38341836902)
通过全部 5/5 路线、35/35 合同，五份 ZIP digest、manifest、inventory 与 JUnit
独立验证通过且无跳过。weekly 工作流 `382781923` 已启用，API 状态 `active`，
cron 为 `23 3 * * 1`；实际成功事件为 `workflow_dispatch`，不声明 cron 已执行。
`af01a81` 证明合入与软件 CI，性能样本仍只绑定 `41ba8f4`。

本地 ledger 已如实标注 `development`、WSL 和 clean 工作树状态；每边 380 项必需样本
成本未观测，保持 `null` 并记录原因，两边均 `promotion_eligible=false`。
完整的本地场景与样本量也不能满足
`--require-fixed-lab`、5%/3% 推广判断或干净精确提交的双平台发布验证。
2026-10-13 仓库 runner 只读检查返回零个已注册 self-hosted runner；原生 Linux fixed
runner 与完整 observer 成本仍是正式 HP0 的未满足条件，不能把 WSL 重新标记为原生。
本轮已按用户决定以 `DEFER` 收束本机资源执行；合入与 weekly 启用/手动验证也已完成。
以下正式实验室条件保留为未来推广门，不作为本轮继续等待资源的任务。

> **当前性能推广前沿为 HP0：成本账本与固定性能实验室。** schema、默认关闭且非安装的
> benchmark suite、validator/CI guard 已实现；正式闭环仍需选择干净精确提交，在固定原生
> Linux/epoll 与 Windows/IOCP runner 上补齐 observer 成本，并各执行 1 次不计入 warmup
> + 至少 10 次正式样本。允许同时开展至多一个 `EXPERIMENTAL-PRESTUDY` 实现原型，但
> 它必须默认关闭、非安装、不导出且不进入默认 Core 数据路径。HP0 关闭前，HP1–HP8
> 仍不得输出 `INTEGRATE`、切换默认路径、增加稳定发送 API、发布 coroutine target 或
> 推广高级 io_uring capability。
