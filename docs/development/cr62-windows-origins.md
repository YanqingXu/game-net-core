# CR6.2 Windows 线程来源和私有页复验

## 冻结条件

沿用 [CR6](cr6-client-endurance.md) 和 [CR6.1](cr61-resource-attribution.md) 的完整工作量、资源门限和退出规则。新建两端 Release 库、独立安装前缀和消费者。启用 GATEWAY_RECOVERY_STORAGE，正式程序禁用所有探针。两端各跑 GW 和 CR1 到 CR5 独立 50 轮，单进程两窗预热及 60 个实测窗，双钟各满一小时。保留原始票、所有不利运行和独立摘要。Windows 每位置线程上浮最多 2，私有字节上浮最多 12 MiB，三次严格增长合计至少 64 KiB 仍须判退。所有其他上限、平台增长判定和迟到检查不变。不用诊断数据抵消正式结果。

## 待证假设与反例

现有 CR6.1 的第 101、201 票见到额外线程，旧 CR6 第 100 票也曾发生。按进程年龄、临时场景开始时间及线程实际生存期区分，不预设固定五分钟周期。观察对象仅为本次安装消费者。用独立观察进程中的已知系统线程池回调与普通线程作正负对照，比较 Win32 启动例程。不能仅用 ntdll、等待状态、创建时间、数量或序号判定来源。区分线程执行入口与提交工作的调用方，无法证明的来源保留未知。禁止输出地址、读取内存内容、修改调度、注入或暂停线程。

## 线程与生命周期

常驻 C、M、L、两个 N 在各自线程登记，协调者等待原有握手。监督器用完整 PID、TID、创建时间绑定观察到的线程，在外部查询、校准和关闭只读句柄。线程号可复用，已经退出的一代不可复活。记录各代首次与末次可见票，能取到系统退出时间时再报告精确时长。相邻观测不是原子视图，交叉边界需单列。额外线程不参与任何游戏循环，归因不得改变原始门禁计数。

## 诊断和独立复验

使用额外 Windows 探针程序。混合诊断走原 62 窗的完整节拍。另跑两组各 13 个一分钟窗口的真实 TcpClient 对照，跨越 300、600 秒。常驻组只保留原玩家和心跳，错开组将每窗临时场景延后 15 秒开始。所有组都保持每窗 20 对实收、常驻身份、退出清账和页探针。诊断数据只作因果分析。逐票核对相邻和同位置区间的私有页新增与消失，分别报告默认堆所在分配区、其他区域和进程差额。对齐 HeapSummary 两个计数。分开统计线程集合改变和保持不变的区间。不能以页形状直接指认某一分配或线程栈。

## 缩小触发范围

首批四进程在约 300 秒均观察到两个系统池入口，常驻组无需临时网关。另以同一安装前缀的单线程 Windows 控制程序分开运行空载、仅初始化 Winsock、仅建未连接 TCP 套接字、建立一对回环连接。再将初始化、建套接字和建立回环分别延迟至第 90 秒。每组固定 810 秒、3 秒一次，控制端只在主线程持有与释放套接字，不连接外部服务。系统池回调的校准始终在独立观察器。对照只用于限定触发条件，不能替代网关诊断或验收。若负载重叠造成节拍失败，保留原始记录并将复验与高并发构建错开，不改原门限。

若七组在首次操作时刻不同的情况下仍同时出现线程，增加一个不链接 GameNet 的单线程休眠对照。该程序不进行握手或网络访问。监督器在程序运行 315 秒后才首次取线程快照，并记录 420、615、735 秒的快照以及进程退出时间。仅对实际看到的生命周期作结论。

## 复现方法

1. 按 CR6.1 分开构建安装前缀及正式与诊断消费者。正式配置开启 `GATEWAY_RECOVERY_STORAGE`，关闭 `GATEWAY_RECOVERY_PROBE`、`GATEWAY_ALLOCATION_PROBE`。全新诊断目录只额外开启 `GATEWAY_RECOVERY_PROBE`。保留 CMakeCache、清单、构建输出和程序摘要。单线程对照另用 `cmake -S tests/cmake/gateway_origin_control -B <control> -DGameNetCore_DIR=<prefix>/lib/cmake/GameNetCore`。
2. 每端先运行 `tools/run_gateway_client_endurance.py --build-dir <build> --evidence-dir <suite> --short-suite`。在新目录去掉短套件参数执行正式运行，Windows 另加 `--windows-lifetimes`。保留外层退出码、`measured/run.json` 和 Windows `threads.jsonl` 的独立 SHA-256。使用原 CR6 门禁和双端汇总。另用 `tools/verify_gateway_origins.py --evidence-dir <run> --sha256 <threads-digest> --run-sha256 <run-digest>` 复核线程，单进程资源结果不代表双端放行。
3. Windows 分别运行 `tools/verify_gateway_origins.py --build-dir <probe> --evidence-dir <new> --study mixed`、`residents` 和 `shift`。单线程对照使用 `tools/run_gateway_origin_control.py --build-dir <control> --evidence-dir <new> --mode <mode>`。模式为 `idle`、`startup`、`socket`、`pair`、`late-startup`、`late-socket`、`late-pair` 或 `inert`。仅 late-startup 延后 Winsock 初始化，后两组在起始时初始化。每次都用新目录。回放运行 `tools/verify_gateway_origins.py --evidence-dir <new> --sha256 <digest>`。网关诊断使用 probe.json 摘要，单线程组使用 control.json 摘要并加 `--control`。用 `python -B tests/ci/test_gateway_origins.py <目录> ...` 检查成功采集的记录及其反例。
4. 回放区分全程票 0 到末次在线票和去掉两窗后的区间。相邻差分从票 40 开始，同位置比较以最后一窗预热为第一组基线，两者不累计到一起。页探针在进程内按代发放序号，外部快照在原资源采样之后、确认下一步之前取得，不能直接把内部序号当作外部 TID。外部观察期间只用自己创建的进程。监督器保存映像全路径与相对入口的进程内等价关系，日志只写映像文件名和顺序编号。各观察器独立校准，不跨进程混用编号。按 [PssFreeSnapshot 的句柄归属](https://learn.microsoft.com/en-us/windows/win32/api/processsnapshot/nf-processsnapshot-pssfreesnapshot)在监督器释放本地快照。采样间生灭的短线程可能不可见。
