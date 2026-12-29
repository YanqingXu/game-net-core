# CR6.3 Linux TSan 混合短测 RSS 归因与复验

## 负载与判定冻结

沿用 [CR4](cr4-reconnect-isolation.md)、[CR6](cr6-client-endurance.md)、[阶段存储](cr61-resource-attribution.md)和 [CR6.2 失败记录](../reviews/cr62-windows-origins.md)。旧程序、日志及摘要原地只读。仅改安装消费者与专项工具。仍为两个慢读周期，每次 4 MiB 正文、4 字节网络序长度、256 块控制字节。两轮高水位、真实回环、集中重连、常驻实收、满载拒绝、换代和清账全部保留。

- 协调者保留中继完整实收缓冲，独立检查后原样转发。S 只持有不可变模式、偏移与原来的一次性五秒期限。逐片验证长度头和每个正文字符，交给原 PacketFramer 解码，再核对完整正文与缓冲清空。禁止只验长度、抽样或摘要。其他期望保持普通字节串。禁止改动库的公开接口、重试与调度。
- 每次用新目录。Linux GCC 13.3 Debug TSan 用原 `halt_on_error=1`，不限制历史、分配器或运行库内存，不调节采样相位。独立运行十次混合短测，各自通过原验证器并对成功记录执行反例。250 毫秒周期、125 毫秒容差、128 MiB 原始 RSS 硬限和 64 MiB 阶段映射上限均不变。首轮失败不能被复跑抵消。保留独立 ASan/UBSan、双端 Debug、Release、安装与仓库回归。
- Windows IOCP 与 Linux epoll 各自重新构建安装包，开启阶段存储，关闭探针。每端 50 轮 GW 和 CR1 至 CR5、双钟单进程两窗预热和 60 窗一小时正式验收。保留 Windows 外部线程见证。按各自原始读数判定，保留外层退出、摘要和全部负例。

## 诊断设计

对旧、新逻辑各自单独构建 GCC 13 TSan 和未插桩 Debug。仅诊断版对阶段匿名映射命名。协调者在 CR4 两轮完整结束、全部临时线程 join 后及卸载前，且不持锁时，额外通知监督器。保持原 8 个混合短测握手。独立比较票 3、窗口内密集观测、解除映射前与票 4。每组至少三个新进程。回放逐阶段验证实收、终态、阶次、匹配的 PID、单调时钟、阶段申请和归还、解除映射前后大小。不能用诊断替代原短测，或为获得通过扣除任何页。

监督器仅在本机读取自己启动的子进程 smaps，输出分类和字节计数，不记录地址或页内容。本机编译器为 GCC 13.3，动态库是 Ubuntu 的 libtsan2 14.2.0。实际映射与 [GCC 14.2 的 x86-64 Mapping48AddressSpace](https://raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-14.2.0/libsanitizer/tsan/tsan_platform.h) 一致。跨 shadow 与元数据边界的 VMA 有一个合计 RSS，因此按两个区域的并集合计，核查布局覆盖、库路径与文件摘要。另用 TSan 自有 profile_memory 输出交叉验证。未插桩对照禁止套用 shadow 解释。进程 RSS、阶段驻留、申请峰值和累计申请分别报告，运行库文件与其他匿名区不得直接等同于 shadow。无工具链或布局证据时不得输出确定归因。

## 回归

使用独立构造的真实长度头与数据测试分片、跨块、编号 0 和 255、错误填充、末字节、错长、截断、多余内容和溢出偏移。诊断反例覆盖错误归属、虚拟大小冒充驻留、时序、缺少两轮、错误核销、无效进程与跨档替换。独立摘要用于核验原记录，重算摘要仍须通过语义检查。

## 复现入口

在 Linux x86-64、4 KiB 页和支持命名匿名映射的内核上，用全新目录执行。诊断阶段不要预设 `TSAN_OPTIONS`、`LD_PRELOAD` 或分配器选项。下面示例适用于本轮 GCC 13 和 Ubuntu libtsan2 14.2。未插桩组用另一目录，去掉生产者的 TSan、两端的非 PIE 选项。旧逻辑对照用证据包中的 `baseline` 替换独立消费者源目录，只构建 `gateway_consumer`。该快照保留旧逻辑和相同的诊断握手。

```bash
set -eu
d=$(mktemp -d)
export CC=gcc-13 CXX=g++-13
cmake -S . -B "$d/lib" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=OFF \
  -DGAMENET_ENABLE_EXPERIMENTAL=OFF -DGAMENET_ENABLE_TSAN=ON \
  -DCMAKE_CXX_FLAGS=-fno-pie -DCMAKE_EXE_LINKER_FLAGS=-no-pie
cmake --build "$d/lib" --target gamenet_core gamenet_protocol gamenet_transport \
  gamenet_rpc gamenet_game_session gamenet_game_logic gamenet_broadcast
cmake --install "$d/lib" --prefix "$d/prefix"
for probe in ON OFF; do
  cp -R tests/cmake/gateway_install_consumer "$d/src-$probe"
  cmake -S "$d/src-$probe" -B "$d/$probe" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
    -DGameNetCore_DIR="$d/prefix/lib/cmake/GameNetCore" \
    -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF \
    -DCMAKE_CXX_FLAGS=-fno-pie -DCMAKE_EXE_LINKER_FLAGS=-no-pie \
    -DGATEWAY_RECOVERY_STORAGE=ON -DGATEWAY_RSS_PROBE="$probe"
  cmake --build "$d/$probe" --target gateway_consumer
done
cmake --build "$d/OFF" --target gateway_frame_test
"$d/OFF/gateway_frame_test"
for n in 1 2 3; do
  python3 -B tools/run_gateway_rss.py --build-dir "$d/ON" --evidence-dir "$d/probe-$n" > "$d/probe-$n.sha256"
  python3 -B tools/verify_gateway_rss.py --evidence-dir "$d/probe-$n" --sha256 "$(cut -d' ' -f1 "$d/probe-$n.sha256")"
done
python3 -B tests/ci/test_gateway_rss.py "$d"/probe-?
```

诊断监督器独立读取每个 VMA 的 RSS，在两次解除慢读限制前、每次排空后和释放整个阶段前握手。主循环和工作循环不参与读写监督管道。握手改变耗时，独立诊断只能解释归因。运行库逐秒时间戳须覆盖测量终点，容许一秒取整差。普通消费者用原监督器执行混合短测，保留每次退出码、原摘要、判定和反例。所有进程都计入结论。

```bash
export TSAN_OPTIONS=halt_on_error=1
failed=0
for n in $(seq 1 10); do
  p="$d/smoke-$n"
  rc=0
  python3 -B tools/run_gateway_client_endurance.py --build-dir "$d/OFF" --evidence-dir "$p" --smoke || rc=$?
  echo "$rc" > "$p.exit"
  if [ "$rc" -ne 0 ]; then failed=1; continue; fi
  sha256sum "$p/measured/run.json" > "$p.sha256"
  python3 -B tools/verify_gateway_client_endurance.py --smoke --evidence-dir "$p" \
    --run-sha256 "$(cut -d' ' -f1 "$p.sha256")" &&
    python3 -B tests/ci/test_gateway_client_endurance.py "$p" || failed=1
done
test "$failed" -eq 0
```

双端 Release 独立安装、50 轮短测和每端连续一小时双钟实测沿用 [CR6 判定流程](cr6-client-endurance.md)。两端都只开启阶段存储，Windows 另启用 [CR6.2 外部线程记录](cr62-windows-origins.md)。
