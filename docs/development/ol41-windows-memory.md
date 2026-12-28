# OL4.1 Windows 内存增长归因与稳定性复验

沿用 [OL4 原始门槛](ol4-resource-stability.md)和 [OL3 的五种负载](ol3-overload-isolation.md)。范围限于真实 TCP 的独立安装包消费者。生产库、默认 TCP 配置、公开接口及 HP0 均不变。

## 问题拆分

- **发送块已经释放，页仍可能提交。** 在 Windows，连接 owner 收到应用的 send 后为该段建立稳定字符串，IOCP 完成后才可销毁。原测试为单帧连续提交 256 个 16 KiB 块和 4 字节尾段。在相同进程、相同采样点比对分配、删除、默认堆和私有页，能区分仍在使用的发送存储与堆暂时保留或重新使用的页。
- **工作集只反映驻留。** 已提交且未驻留的页会影响 Private Bytes。另有其他私有页、代码和映射影响工作集。分别记录发送范围的提交与驻留、全进程 MEM_PRIVATE 提交与驻留、进程 PrivateUsage 和 WorkingSetSize。HeapSummary 只覆盖默认堆，各层读数不能相加。
- **集中登录还有独立的接收成本。** 发送分组后仍观察到一次 168 KiB 默认堆提交增长。补充诊断在申请内存前后只读查询默认堆，记录请求大小及提交差额。一次集中登录期间，1,032 字节与 4,096 字节请求分别伴随 36 KiB 与 132 KiB 增量。前者与 Buffer 的初始容量加预留区相符，后者与 IOCP 独立读存储相符。进程堆采样可能并发，单个差额不能证明唯一调用栈。

## 修复及不变量

1. [Windows 持续过载路径](../../tests/cmake/gateway_install_consumer/Gateway.cpp)按 1 MiB 分组，整帧仍有 4 次大段提交和 4 字节尾段。网络线程 N 只在自己的回调中投递。对端按原来的 16 KiB 逐字节核对 256 个编号及完整长度。传输必须两次保持暂停且积压至少 64 KiB，两名健康玩家仍需实收，慢读放开后四级待发分别清零。内核接收进度及瞬时积压可变化。保留 GW 短用例和 Linux 原粒度。
2. [Windows 接收上限](../../tests/cmake/gateway_install_consumer/TcpPressure.cpp)仅对持续过载夹具收紧到 1 KiB。最大入站突发是两个 32 字节命令加长度前缀，共 72 字节。4 MiB 数据是出站回复。每条连接关闭时，N 通过公开快照确认读存储峰值为 1 KiB，当前占用为零。未引入池、强制堆回收或工作集裁剪。
3. 收到最后一个 JOINED 时，N 仍可能尚未发布发送记录，IOCP 也可能尚未归还预算。协调者通过 M 读取数值，等待十名玩家就位、单播发送数加已完成广播数等于绑定数加输出数、全部输出预算结清。此后才发布集中到期起点。M、L、N 均不等待采样或互等。复核程序同时约束八条登录回复的网络发送记录与对端实收，允许这两类事件互换先后。
4. 监督进程使用 Windows 进程快照中的目标 PID 线程数，避免每个样本遍历全机线程。原 250 ms 周期、125 ms 允许延迟、两个完整预热窗口、全部增长规则及绝对上限保持不变。校准与正式执行分进程，生产验收路径不链接分配探针。

## 可复现的诊断

按 [OL1 构建步骤](ol1-continuous-gateway.md)准备安装前缀。另建 Windows 单配置 Release 探针，使用同一二进制分别执行旧粒度与新粒度。两个进程均执行 2 次预热和 12 个实测窗口，两组只改变大帧分组。每次使用全新证据目录。

```sh
cmake -S tests/cmake/gateway_install_consumer -B out/ol41-local/probe -G Ninja -DCMAKE_BUILD_TYPE=Release -DGATEWAY_ALLOCATION_PROBE=ON "-DCMAKE_PREFIX_PATH=$PWD/out/gw1-local/prefix"
cmake --build out/ol41-local/probe
python tools/run_gateway_allocations.py --build-dir out/ol41-local/probe --evidence-dir out/ol41-local/pair --windows 12
python tools/verify_gateway_allocations.py --evidence-dir out/ol41-local/pair
python tests/ci/test_gateway_allocations.py out/ol41-local/pair
```

[探针](../../tests/cmake/gateway_install_consumer/AllocationProbe.cpp)只在独立诊断构建中替换普通 C++ 分配与释放。N 用线程局部标记限定 send 调用，记录不小于该段大小的请求。每次真实释放在释放线程匹配活跃块。每帧最多 256 条记录。协调者在 M 返回后复制数值，解锁后通过 VirtualQuery 和 QueryWorkingSetEx 统计去重的私有页。数值地址仅在进程内用于页匹配，不读取已释放内容，不保留对象，不写地址，下轮覆盖。页地址可以复用，重叠量描述当前映射。诊断会改变时序与内存布局，不能替代干净的 Release 验收。

[复核器](../../tools/verify_gateway_allocations.py)按 PID 和票号关联三份原始记录，检查完整负载、持压、分配数、释放数、字节、页及堆上界。相关系数只在同一阶段跨实测窗口计算。常量序列无相关系数。缺失、重复、误归属或矛盾记录均阻断诊断复核。[反例](../../tests/ci/test_gateway_allocations.py)还重放 OL4 触发过的两条增长序列。

## 双端正式复验

在未启用探针的独立 Release 消费者上每端执行两次以下命令，各用新目录。按 OL4 原规则独立校准及判定。两组均需通过，保留失败和诊断记录，不拼接窗口。

```sh
python tools/run_gateway_endurance.py --build-dir out/ol1-local/gateway --resource-windows 12 --evidence-dir out/ol41-local/run1
python tools/verify_gateway_resources.py --evidence-dir out/ol41-local/run1
python tests/ci/test_gateway_resources.py out/ol41-local/run1
```

## 本地结论

以 GW6 的 `b338727` 加本地 OL0–OL4.1 增量验证。**OL4 的双端开发验收通过。** 下面每行对应一个独立进程的 12 个实测窗口，范围只含各阶段合计 60 个静稳点。每次运行始终保留同一服务器、两个网络线程和两名常驻玩家，结束统一排空。禁止跨行拼接趋势。

| 平台及组别 | 采样总数（含预热） | 静稳点回到 R | 静稳资源范围，内存单位 KiB |
|---|---:|---:|---|
| Windows IOCP 首组 | 445 | 60/60 | 96 句柄，Private Bytes 1,540–1,628，工作集 5,200–5,248，默认堆提交 464–472 |
| Windows IOCP 复测 | 448 | 60/60 | 96 句柄，Private Bytes 1,544–1,636，工作集 5,252–5,304，默认堆提交 456–476 |
| Linux epoll 首组 | 444 | 60/60 | 16 FD，RSS 21,716–21,736 |
| Linux epoll 复测 | 446 | 60/60 | 16 FD，RSS 21,768–21,788 |

原 OL4 资源复核器逐字节未变。两份历史增长记录、一次超时采样、一次集中登录记录次序错误和一次仅修改发送分组后的增长记录仍被拒绝。正式两组的最大采样延迟为 Windows 16.617 ms、Linux 0.820 ms。Windows 使用 MSVC 19.52，Linux 使用 WSL2 Ubuntu 22.04 与 GCC 14.3。

### 诊断证据及边界

- 首组旧粒度对照的集中到期静稳点（票号 110、120、130、140），每轮 256 个发送块均已释放，默认堆已分配量均为 255,291 字节。Private Bytes 依次为 1,800、1,856、1,980、3,036 KiB，已释放发送范围中仍提交的私有页依次为 40、96、220、1,276 KiB。两者每一步的增量都相同，合计 1,236 KiB。
- 同次对照的票号 40 至 50，工作集增加 144 KiB，私有驻留页增加 144 KiB，其中发送范围的驻留页增加 140 KiB。提交和驻留变化可以分离，不能从工作集涨幅反推未释放字节数。
- 最终探针对照固定 1 KiB 接收上限。计入两次预热，旧粒度共分配并释放 3,584 个大块，分组后为 56 个。分组后全部 60 个实测静稳点上，本轮发送范围内仍提交及驻留的私有页均为零。另一次集中登录的大小对照中，收紧接收上限后未再观察到 4,096 字节申请伴随的 132 KiB 堆扩张。

每端 Release 默认测试 141 项、安装检查 2 项、独立网关 23 项及另三轮 69 项均通过。Linux Debug 下 ASan/UBSan 和 TSan 分别通过 23 项网关用例与两轮压力路径。34 个稳定头文件与 NS5 评审基线指纹一致。结论仅覆盖上述负载与配置，不能排除其他分配路径的留存。OL5 再验证更大的常驻集合与长时间混合负载。
