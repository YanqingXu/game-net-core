# CR6 综合耐久与本地正式验收

依据 [CR0 矩阵](cr0-client-recovery.md)与 [CR5](cr5-gateway-restart.md)，沿用 GW/OL 独立 CMake 安装包消费者。执行前冻结以下规则。两端分别使用同一源码候选的独立安装前缀，普通 Release 不启用诊断探针或替代分配器。短测、混合运行和 23 项 GW 在每端使用同一可执行文件。记录配置、候选源码摘要、清单、二进制摘要和原始证据。远端 CI、发布与 HP0 不属于本轮。

## 连续运行

- 单进程内保留一个独立常驻网关，两个真实 TcpClient 分居两个 N，另有 C、M、L。启动时依次登录 alice、bob。每次检查都核对原连接、绑定、双索引和实际帧。序号从 1 连续递增。只有协调者等待，C 独占客户端，每人一个 5 秒期限，单连接输入与待发各 1 KiB。M 按单调时钟检查 30 秒空闲，命令先更新心跳。常驻路径不记录逐次分帧历史。每次检查两个客户端均完成新心跳实收，队列、分帧余量、计时捕获、未决项和待发归零。
- 每窗按原顺序执行 CR1 至 CR5，各用原场景、期限和完整验收条件。共六个临时网关、47 次服务端接入和 78 个接纳命令，包含自动恢复、旧消息隔离、集中重连与一次计划内同址重启。各场景使用新线程并完整 join。各阶段结束后常驻玩家分别往返，最后再均匀安排 15 对心跳至窗末。常驻网关始终不重启。临时网关按场景独立创建，跨重启的客户端保留按 CR5 执行。
- 正式入口 `--cr6 62`。两窗完整预热，随后 60 个实测窗口，每窗从上次静稳确认后计时，最后一次心跳在本窗满 60 秒时发出。每窗 20 对真实往返。进程内和监督端单调时钟从第二窗最后静稳点到末窗最后静稳点均须达到 3,600 秒。启动、预热和最终退出不抵扣。每个短场景上限 30 秒，常驻相邻确认最多间隔 30 秒，每窗上限 65 秒，进程总上限 4,080 秒。任何失败须保留证据并从头重跑。禁止拼接。短模式 `--cr6 1` 仅一窗五阶段和一个额外检查，不得推广。
- 原场景完成后重置诊断回调。每场景两路日志均按 PID、窗口、阶段分段。原生诊断按字节保存。消费者保留固定计数和两个常驻传输见证，临时状态沿用各自上限。监督端最多 4 个通知和 32 批日志，每批 64 KiB 加至多 512 字节。逐段回放，每段至多 3072 行，每行至多 512 字节，去换行差异的摘要最多 310 个。资源样本流式处理。拒绝漏项、重复、错代、跨窗替换、因果倒置、伪造终态、错误采样及篡改归档。

## 资源与判定

外部监督进程复用 [OL4](ol4-resource-stability.md) 的系统读数、250 毫秒周期、125 毫秒周期容差、硬上限和静稳上浮量。每次常驻确认、首次在线和排空后均独立握手取样。两个时钟相对偏差最多 250 毫秒。末次静稳前至少六个线程。Windows 同时核对默认堆已分配与已提交，Linux 核对 FD、线程和 RSS。

每窗相同位置与第二次预热的同位置比较。Windows 句柄、线程、Private Bytes、工作集、默认堆已分配最多分别增加 4、2、12 MiB、16 MiB、1 MiB。Linux 静稳 FD 和线程不得增加，RSS 最多增加 12 MiB。硬上限覆盖预热和压力。每轮重复创建并回收不同工作线程和大帧，另对每个位置的六个连续十窗中位数应用 OL4 增长判定。三次严格上升累计至少 64 KiB 或一个计数，或四次不下降且至少两次增加并累计至少 1 MiB 或两个计数即失败。保留原始逐点读数。不得更换样本、截断窗口或忽略退出失败。

### Linux 对照登记

默认配置第 21、61 票静稳 RSS 分别为 32,722,944 和 49,831,936 字节，增长 17,108,992 字节，超过原 12 MiB 上限。保留默认运行，不追改判定。在第二次启动前单列 `--linux-mmap` 方案，仅给同一个 Linux 消费者子进程传入 `MALLOC_MMAP_THRESHOLD_=131072`。仍使用系统分配器，固定大块分配映射阈值，不主动清空堆、不修改系统配置。保留原始负载、所有资源阈值、完整预热和一小时实测。记录两份独立证据。对照结果不得推广至默认分配条件。

### Windows 对照登记

默认配置前 20 窗的逐窗工作集中位数从 6,160,384 增至 6,778,880 字节，默认堆已分配仍约 266 KiB。此时未完成四个十窗区间，尚不能判定持续增长。针对线程频繁创建、调度范围与进程内存变化的关系，另登记 `--windows-pair`。仅新监督进程和其子进程使用逻辑处理器 0、2，掩码 5。子进程每次取样均须读回匹配掩码。结束时还原监督进程的原掩码。沿用同一消费者、原并发度、负载、时钟及全部门限。不归因至特定堆策略。默认结果独立保留，受限调度结果不得外推。

### Windows 应用清单对照登记

默认运行已触发 Private Bytes 持续增长，双处理器运行前三组中位数仍有上升。另行登记同源码、全处理器、独立 Release 安装包消费者的[应用清单](../../tools/cr6-windows-segment.manifest)对照。通过应用清单请求 Windows 的 Segment Heap。系统堆策略仅作用于该进程，不引入自定义 new/delete、外部分配器、压缩或裁剪操作。记录清单摘要并从最终二进制提取嵌入的声明，结论只覆盖该声明的程序和当前操作系统。新程序必须独立重跑 50 轮 GW 和 CR1–CR5，并从头完成同一小时负载。禁止借用普通构建的短测。保留全部失败和原始判定。

### 独立复验边界

同一 Segment Heap 清单程序的首轮与密集短测交叠，票 100、101 观察到 9 个线程，同位置第二预热窗为 6，判退。预先约定在该程序的全部独立短测结束后只做一次相同配置的完整复验。保留并行的其他长测。另从外部抽查同一消费者的线程号和创建时间，只用来观察是否持续留存，不能扣除任何线程或替代原静稳计数。前次失败仍限制结论。

WSL 外层登录脚本的退出码单列。若登录脚本退出非零，即使子进程已退出且采集端输出成功也不作为最终放行证据。Linux 固定映射阈值组另用非登录脚本明确记录采集端和外层退出码。所有复验都重新预热，完整实测一小时。

## 双端清单

普通 Debug、Release 各重跑默认 141 项、独立安装 2 项及 GW 23 项。Release 各 50 轮 CR1–CR5 独立进程及 50 轮 GW，另跑 OL 短测。Debug 各完成一轮 CR1–CR5 和混合短测。Linux ASan/UBSan 含泄漏检查和 TSan 分别构建库和消费者，跑 GW、CR1–CR5 及混合短测。双端正式证据与短测分目录。复核同线 API、历史报告、仓库检查及独立只读审查。结果见[本地验收报告](../reviews/cr6-client-endurance.md)。

## 复现

在每端的仓库根目录运行，使用 CMake、Ninja、Python 3.10+ 及对应的 C++23 编译环境。示例使用全新目录。Windows 在 MSVC 开发者终端执行，`python` 可换成 `py -3`。跨系统复制时保留源码行尾。消费者只通过安装包导出的目标链接。Debug 使用独立目录，把两处构建类型改成 Debug，仅执行混合短测。

```text
cmake -S . -B out/repro/producer -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build out/repro/producer --parallel 4 --target gamenet_core gamenet_protocol gamenet_transport gamenet_rpc gamenet_game_session gamenet_game_logic gamenet_broadcast
cmake --install out/repro/producer --prefix out/repro/prefix
cmake -E copy_directory tests/cmake/gateway_install_consumer out/repro/source
cmake -S out/repro/source -B out/repro/client -G Ninja -DCMAKE_BUILD_TYPE=Release -DGameNetCore_DIR:PATH=out/repro/prefix/lib/cmake/GameNetCore -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF
cmake --build out/repro/client --parallel 4
python -B tools/run_gateway_client_endurance.py --build-dir out/repro/client --evidence-dir out/repro/smoke --smoke
python -B tools/verify_gateway_client_endurance.py --evidence-dir out/repro/smoke --smoke
python -B tests/ci/test_gateway_client_endurance.py out/repro/smoke
python -B tools/run_gateway_client_endurance.py --build-dir out/repro/client --evidence-dir out/repro/suite --short-suite
python -B tests/ci/test_gateway_client_endurance.py out/repro/suite --short-suite
python -B tools/run_gateway_client_endurance.py --build-dir out/repro/client --evidence-dir out/repro/formal
cmake -E sha256sum out/repro/formal/measured/run.json
```

分别为对照组新建输出目录，仅在最后一条采集命令增加对应开关。Linux 的默认环境须清除继承的 `MALLOC_MMAP_THRESHOLD_`。WSL 可在 Linux 文件系统采集，结束后原样复制证据。不得直接裸跑 [消费者](../../tests/cmake/gateway_install_consumer/ClientEndurance.cpp)，静稳票依赖[监督进程](../../tools/run_gateway_client_endurance.py)握手。

Windows 应用清单组须另建一个消费者目录，使用同一个 Release 安装前缀。在上述消费者配置命令增加 `-DCMAKE_PROJECT_GameNetGatewayConsumer_INCLUDE:FILEPATH=<仓库绝对路径>/tools/cr6-windows-segment.cmake`。该[可选 CMake 文件](../../tools/cr6-windows-segment.cmake)仅为消费者加入清单。短套件指定新构建目录，保留默认命令参数。混合短测和正式采集都加 `--windows-segment`，需要开发者终端的 `mt.exe`。采集与回放都检查嵌入声明，禁止与双处理器组叠加。

仅在监督进程成功退出且输出 `CR6 captured` 后将上述摘要单独留存。以下尖括号替换为真实路径或已留存的摘要。正式回放按[窗口](../../tools/verify_gateway_client_windows.py)核对五组原场景和常驻因果关系。额外核对最后 15 次心跳偏离等分位置不超过两个时钟容差，共 500 毫秒。每端单独执行前三步，最后一步在汇总机上执行一次。

```text
python -B tools/verify_gateway_client_endurance.py --evidence-dir <capture> --run-sha256 <digest>
python -B tests/ci/test_gateway_client_endurance.py <capture> --formal-sha256 <digest>
cmake -E sha256sum <capture>/verdict.json <capture>/junit.xml
python -B tools/verify_gateway_client_acceptance.py --windows <win-capture> --windows-suite <win-suite> --windows-sha256 <win-digest> --windows-exit <win-exit> --linux <linux-capture> --linux-suite <linux-suite> --linux-sha256 <linux-digest> --linux-exit <linux-exit>
```

[单端回放](../../tools/verify_gateway_client_endurance.py)在资源趋势失败时仍写出失败报告并返回非零。仅诊断时可省略原摘要。[反例](../../tests/ci/test_gateway_client_endurance.py)覆盖重新计算本地摘要后的语义错误。完整有效段互换需要依赖外存的原摘要，不能从已被改写的目录重新取信。[双端检查](../../tools/verify_gateway_client_acceptance.py)要求两个原摘要、同一源码清单、各端同一可执行文件、50 份完整 GW 报告和五组独立短测。摘要仅约束内容一致性，不提供发布签名。Debug、消毒器、默认测试、安装包、OL 和仓库检查另行核对。

双端汇总还须提供实际保存的两条采集命令退出码。若两端结构有效，汇总会分别写出结果，任一端退出非零或资源门失败都返回非零。采样迟到仍按原 125 毫秒限值判退。仅当顺序和完整性允许继续读取时，报告另计迟到次数并保留功能回放，任何一次迟到都使正式验收失败。监督者的超时保护只影响在线终止时机，离线回放统一按相邻静稳票上限和两钟偏差验证，不能把后加的保护算入先前进程。
