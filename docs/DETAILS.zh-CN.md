# IntelHybridCores：详细说明

这是 [README](../README.zh-CN.md) 背后的完整参考：每个选项、如何阅读计数器、实测数据，以及各个部分在内核侧的
工作原理（可用于移植到其他 macOS 版本）。其他语言：[English](DETAILS.md) · [Português](DETALHES.pt-BR.md)。

## 选项详解

**电池 ↔ 电源：** 启动参数 `hcpower=B,A`（例如 `hcpower=4,2`）让电池使用模式 B、接电源使用模式 A；运行时可用
`sysctl debug.hc_power="4,2"` 开启，`"0"` 关闭。只有电源来源变化时模式才会切换，因此手动设置的
`debug.hc_mode` 会保持到下一次插拔电源。严格模式钩子不可用时模式 4 会回退
到模式 3。0.5.2 起电源来源检测改为事件驱动（见 Panther Lake 一节）。

**封装 PL1（可选，默认关闭；自 0.4.0 起）：** 许多笔记本 BIOS 在 RAPL 限制的 MMIO 副本（`MCHBAR + 0x59A0`）中
把封装长期功耗限制（PL1）设成 TDP，把真正的限制留给厂商的 Windows 软件（Intel DTT 和 OEM 工具会在接电源时
提高限制）。macOS 没有这些软件，所以持续负载下 CPU 会停在 TDP（i5-13450HX 为 55 W，而 Windows 在接电源时可达
157 W）。启动参数 `hcpl1=B,A` 将 MMIO PL1 设置为电池 B 瓦、接电源 A 瓦：

| 值 | 含义 |
|---|---|
| `N`（10–250） | N 瓦 |
| `0` | 保持 BIOS 值 |
| `msr` | 复制 BIOS 写入 MSR 0x610 的 PL1（只去掉额外的 MMIO 上限，不自行增加数值） |

示例：`hcpl1=55,157`（本机笔记本，与 Windows 一致），`hcpl1=0,msr`（电池用 BIOS 值，接电源用 MSR 值）。没有电池
（台式机）时使用接电源的值。CPU 会遵守 MMIO 和 MSR 两者中的**较小值**，因此仅提高其中一个可能没有效果；
`sysctl debug.hc_pl1_info` 会显示两者、有效 PL1、锁定锁、TDP 和可配置 TDP 档位。选择数值时可对照 Windows
（HWiNFO 或 ThrottleStop 可显示接电源时的 PL1）。插件只写入 MMIO PL1：绝不修改 MSR、PL2、时间窗口或 BIOS 锁定的
寄存器（第 63 位）。如果有其他程序改动它，每 5 秒会重新应用（睡眠/唤醒）。运行时（需要 root）：
`sudo sysctl debug.hc_pl1="55,157"`（自动），`="110"`（手动），`="off"`（恢复 BIOS 值）。**更高的 PL1 意味着
更多发热：** 满载时 CPU 可能达到 TjMax（本芯片 100 °C）并自行降频保护，与 Windows 一样；如果希望更凉快，
请使用较低的接电源数值。

**超线程：** 默认开启；运行时 `sysctl debug.hc_smt=0/1`，启动时 `-hcsmtoff`。

**吞吐量（默认关闭）：** 运行时 `sysctl debug.hc_tput=1`，启动时 `-hctput`。前台任务先使用空闲 P 核主线程，
然后是 E 核，最后才是繁忙 P 核的超线程兄弟线程，因此大量线程的批处理（编译、渲染）会使用所有物理核：
空闲的 E 核比与其繁忙双胞胎共享执行资源的 P 核兄弟线程做更多工作。单个线程仍会拿到空闲 P 核。需要启用
超线程处理（`hc_stat` 中的 `smt`）。在 i5-13450HX（6P + 4E，模式 2，接电源）上实测，10 个固定 CPU 循环副本：
短时间（~10 s）关闭 9.2–10.3 s，开启 8.1–8.5 s（快约 15%）；持续（~30 s，受功耗/温度限制）4 轮平均关闭
36.4 s，开启 34.1 s（快约 6%，有噪声）；约 1 分钟风扇 100%：73.3 s 对 72.0 s（在噪声范围内）。收益在短时爆发中
最大，此时 CPU 仍运行在持续功耗上限之上；一旦封装受限，哪些核运行工作在本笔记本芯片上影响很小（持续上限更高
的桌面芯片可能保留更多收益）。前台选择中 E 核占比 9–13% → 27–32%。单副本约 30 s：关闭 32.4–32.8 s，开启
30.3–33.1 s；约 1 分钟：关闭 65.4–68.0 s，开启 64.4–71.1 s（无惩罚）。其他机器报告：在 i7-12700F 台式机
（8P + 4E，[issue #2](https://github.com/rodgod-rr/IntelHybridCores/issues/2)）上前台选择中 E 核占比从 5%
升到 25%，但 Unreal Engine 5 干净重建耗时相同（关闭 1277.6 s，开启 1276.2 s，934 个动作，12 个 clang
worker），ShaderCompileWorker 构建差异在同一 boot 的对照中消失。在 i9-13900H 笔记本（6P + 8E，
[issue #1](https://github.com/rodgod-rr/IntelHybridCores/issues/1)）上，10 或 14 个固定 CPU 循环副本的差异在
±1.5% 内（轮间噪声），而单个副本在 3 轮中开启后都快约 8%（7.64 s → 7.02 s）。到目前为止，它在任何测试芯片上都
**不会**加速饱和构建：E 核带来的收益大约被不再使用的超线程兄弟线程抵消。默认关闭；除非你自己的测量显示收益，
否则保持关闭。选择计数器会夸大放置变化的程度；`sysctl debug.hc_stat=N`（见安装部分）会按时间测量。

**核心总数**（`sysctl debug.hc_perf`，启动参数 `hcperf=N`）：

| 值 | `hw.perflevel` 与标签 | `hw.physicalcpu(_max)` | `machdep.cpu.core_count` / `cores_per_package` / `logical_per_package` |
|---|---|---|---|
| 0 | 内核值 | 内核值 | 内核值 |
| 1 | 修正 | 真实核心数 | 真实核心数 / 线程数 |
| **2**（默认） | 修正 | 真实核心数 | 内核值 |
| 3 | 修正 | 内核值 | 真实核心数 / 线程数 |

默认值为 2 是因为"关于本机"（见注意事项）。

其他启动参数：`-hcoff`（全部关闭）、`-hcschedoff`（不挂钩调度器）、`-hcperfoff`（不修改 `hw.perflevel`、总数或
标签）、`hcpl1=B,A`（封装 PL1，见上）。

## 阅读 `debug.hc_stat`

`state 1` = 调度器已挂钩；`strict-ok` = 模式 4 可用；`smt` = 已处理超线程；`auto` = 电池/电源自动切换开启；
`tput` = 吞吐量开启。计数器显示有多少选择落到了请求的类型（`bg E/P`、`fg P/E`），对于 P 核上的前台任务，还显示
有多少落到主线程（`smt prim`）、兄弟线程空闲的副线程（`sec-free`）或兄弟线程繁忙的副线程（`sec-cont`）。`moved`
统计从 P 核移走的后台线程：严格模式 4 中总是计数，模式 2/3 中仅当有空闲 E 核时计数，所以模式 2 中较大的 `moved`
是正常的。`strict` 组只在模式 4 计数：`refused`（一个 P 核从共享队列拒绝了后台线程）和 `swapped`（后台线程被送到
E 核而不是 P 核）。0.3.1 之前 `moved` 打印在 `strict` 组内。写入任意值（`sysctl debug.hc_stat=0`）会清零计数器，
用于单独测量某个工作负载（如一次构建）。这些计数器统计的是调度器*选择*次数，而不是时间：停留在一个核心上的线程
选择很少，不断被抢占的线程选择很多，而且系统每个前台线程都会计入，因此它们只表示变化方向，而不是各类型核心实际
运行了多久。自 0.3.1 起，写入秒数（`sysctl debug.hc_stat=120`，最大 3600）还会清零计数器并在该时间内每 10 ms
采样所有 CPU；`hc_stat` 末尾会追加 `occ N smp: P a/b (HT pair c) E d/e, E idle while HT pair busy f%`：
平均繁忙物理 P 核数（共 b）、两个超线程都繁忙的 P 核数、繁忙 E 核数（共 e），以及采样中某个 E 核空闲而某个
P 核同时运行两个线程的样本占比（采样时状态为 `running`）。采样器自身运行的 CPU 计为空闲，因此所有 CPU 都忙时
平均值最多会少一个逻辑 CPU。不写数字则不采样，也没有周期性唤醒。Panther Lake / LP-E 扩展的字段见后面一节。

## 在其他 macOS 版本上获取偏移（0.5.0）

当找不到 25G332/25G342 的指令字节时，调度器和严格模式的偏移会从同一批指令中读取，把结构体位移当作通配符
（思路来自 [adjirade fork](https://github.com/adjirade/IntelHybridCores)）。每个字段在所有匹配中必须只得到
一个处于合理范围的值；如果缺失或存在歧义，该部分保持关闭（`state 7`）。`-hcresolve` 即使偏移表匹配也强制走
签名路径，`-hcnoresolve` 只使用偏移表。`sysctl debug.hc_selftest` 打印 `ok`/`FAIL`、每组偏移来自偏移表
（`tab`）还是签名（`sig`），以及所有正在使用的偏移。`tools/check-layout.py` 可以在升级前检查内核二进制。

## 工作原理（以及如何移植到其他版本）

所有代码都在 [`src/IntelHybridCores.cpp`](../src/IntelHybridCores.cpp)。xnu 源码参考：
[apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu)，标签 `xnu-12377.121.6`。

### 1. 核心类型
在每个 CPU 上执行 CPUID `0x1A`（`mp_rendezvous_no_intrs`）：`0x40` = Core（P），`0x20` = Atom（E）。CPUID `0xB`
提供 x2APIC id（物理核心），CPUID `4` 提供缓存及共享 L2 的 CPU 数量。LP-E 的识别见 Panther Lake 一节。

### 2. 调度器
Intel 使用的调度器是 `dualq`，它调用 `choose_processor_smt`（`sched_prim.c`）。该函数已经会查询两个 per-pset
掩码，而在 Intel 上它们始终为零，因为只有 ARM 性能控制器会写入：

- `perfcontrol_cpu_preferred_bitmask`（pset+`0x8a0`）：在空闲 CPU 中优先尝试这些核；
- `perfcontrol_cpu_migration_bitmask`（pset+`0x8a8`）：要避开的 CPU，包括线程上次 CPU 的提示。

钩子根据线程的有效 QoS（`proc_get_effective_thread_policy(thread, TASK_POLICY_QOS)`）填充这两个掩码，调用原
函数后清零。它在 pset 锁下运行，且任意值对内核都是合法的。class 1（后台/维护，以及模式 ≥3 的 utility）得到
`pref = E`、`mig = P`；前台得到 `pref = P`、`mig = E`（以及原有的 P 核 HT 竞争副线程和吞吐量变体）。内核先尝试
`pref`，再尝试不在 `mig` 中的空闲 CPU，最后尝试任意空闲 CPU，并会先用 `mig` 检查上次 CPU 的空闲提示。要在其他
版本找偏移：反汇编 `_choose_processor_smt`，寻找用 `0x8a0(%r13)` 对空闲 CPU 掩码做 `and`，后面紧跟
`cpu_preferred_last_chosen`（+`0x10`）。

模式 4 还需要另外两个钩子，因为空闲的 P 核可以从共享 `dualq` 运行队列直接取线程，而不经过 CPU 选择：

- **`sched_dualq_choose_thread`**：P 核拒绝从队列取出后台线程。该函数是 static 的，地址来自
  `_sched_dualq_dispatch` 表（+`0x30`），由 `choose_processor` 在 +`0x58` 处校验。
- **`sched_dualq_thread_avoid_processor`**（+`0xf0`）：正在 P 核上运行的后台线程会被移走，内核以
  `SCHED_REBALANCE` 重新入队。

### 2b. 超线程
内核根据 CPUID 的 "per package" 字段（叶 1 和 4）构建拓扑。在混合架构芯片上这些字段给出可寻址 id 的最大值
（`machdep.cpu.logical_per_package` = `cores_per_package` = 128），于是内核认为每个核心只有 1 个线程：每个 HT
线程都变成独立核心且自己是主线程（`processor_primary`），`choose_processor_smt` 不知道哪些 CPU 是兄弟线程。该
拓扑在任何 kext 加载前就已建立，插件不修改它。IntelHybridCores 通过 CPUID `0xB` 的核心 id 对 P 核分组（每个物理
核中 CPU 编号最小的是主线程）；对于前台工作，把兄弟线程正在 dispatch/running（`processor->state` ≥ 5）的 P 核
副线程从 preferred 掩码中移除并加入 migration 掩码。

### 3. `hw.perflevel` 与总数
`kern_mib.c` 已经注册了 `hw.perflevel0` 和 `hw.perflevel1`；它们只报告"一个类型"是因为 Intel 的机器函数这样
返回。IntelHybridCores 替换这些节点（从 `_sysctl__children` 找到）的 `oid_handler` 为按类型返回的处理函数：
级别 0 是 P，级别 1 是 E。插件同样替换 `hw.physicalcpu(_max)` 与 `machdep.cpu.core_count` /
`cores_per_package` / `logical_per_package`，并保留原处理函数（用于 `debug.hc_perf=0`）。LP-E 的
`perflevel2` 扩展见 Panther Lake 一节。

### 4. 活动监视器
活动监视器读取 IODeviceTree 的 `cpus` 服务，并在每个子节点上读取 `cluster-type` 和 `logical-cpu-id`。它只读取
`cluster-type` 的第一个字节：`'P'` → Performance，`'E'` → Efficiency，`'M'` → 第三个类型。然后活动监视器
**按 `logical-cpu-id` 排序所有子节点**。PC 上子节点是 ACPI 处理器（`C000@0`、`C00C@38`…，单元地址就是 x2APIC
id），ACPI 通常声明的处理器数量多于实际存在；未使用的处理器会被赋予 64 及以上的 id，从而排在最后。Intel 上
LP-E 标签的处理见 Panther Lake 一节。

### 5. 电池 ↔ 电源
电池服务（`IOPMPowerSource`，如 `AppleSmartBattery`）只在启动时发布一次：插拔电源时**不会**再次触发发布通知。
IntelHybridCores 保留该服务并每 5 秒读取一次 `ExternalConnected`（`thread_call`）。

### 6. 封装 PL1
MMIO RAPL 限制位于 `MCHBAR + 0x59A0`（PL1 在第 14:0 位及使能位 15，PL2 在高 32 位，锁定位 63），TDP 位于
`+0x5930`；功率单位来自 MSR 0x606（本机为 1/8 W）。MCHBAR 位于主桥（PCI 0:0.0）配置空间 `0x48/0x4C`。该页
通过 `IOMemoryDescriptor::withPhysicalAddress` 映射，由 5 秒定时器延迟查找（Lilu 加载插件时 PCI 尚未发布）。
仅适用于 GenuineIntel CPU；PL1 部分在非混合架构 Intel CPU 上也可用。

### 注意事项（每一条都曾导致 panic 或测试失败）

- **"关于本机"根据 `machdep.cpu.core_count` 选择 CPU 名称。** 它把 SMBIOS 处理器类型和该总数组合起来，在 Apple
  发货过的 CPU 表中查找。16 "核"时什么都匹配不到，会显示真实的 CPUID 名称；使用 `0x0F01` 类型（Xeon W，OpenCore
  配置中常见）和 10 核时会匹配 iMac Pro 的 "Xeon W 10-Core"。因此默认值（`hc_perf=2`）修正程序实际读取的
  `hw.physicalcpu`，而保留内核的 `machdep.cpu.core_count`。在 MacBookPro16,1 的 SMBIOS 上把 ProcessorType 设为
  Core i5 代码（该机型只有 i7/i9）会得到 "unknown" CPU。

- **Tahoe 内核使用 LTO 构建。** `ml_get_cpu_types`、`ml_get_cpu_number_type` 等函数被折叠为常量嵌入
  `sysctl_hw_generic`，挂钩这些函数没有效果，因此改为替换 sysctl 处理函数。
- **静态 sysctl 位于 `__DATA_CONST`**，启动后只读：直接写 `oid_handler` 会 **panic**，必须通过 Lilu 的
  `MachInfo::setKernelWriting` 写入。
- **未使用的参数不会传入。** `thread_select` 调用 `choose_thread` 时只传 `(processor, priority)`，因为原函数
  忽略其余参数；第三个参数 `prev` 是垃圾值。
- **拒绝线程必须设置 `must_idle`。** 如果队列非空而 `choose_thread` 返回空，`thread_select` 会死循环。设置
  `processor->must_idle`（+`0x71`），这是内核自身对 NO_SMT 线程使用的退出方式。
- **以相对跳转开头的函数**（`ml_cpu_get_info_type`、`ml_cpu_cache_sharing`、`ml_get_cpu_number_type`）不能使用
  Lilu 的 trampoline。
- **物理地址不是虚拟地址。** 用 `IOMemoryDescriptor::withAddressRange(pa, ..., kernel_task)` 映射 MCHBAR 会把
  它当内核虚拟地址，第一次读取就 panic；请使用 `withPhysicalAddress`。
- **zsh 中 `log` 是内建命令。** 查看系统日志请使用 `/usr/bin/log show`。
- 由 OpenCore 注入的 kext 日志通常不会出现在 `log show` 中；IntelHybridCores 将最近的消息保存在
  `sysctl debug.hc_log`。

## Panther Lake / LP-E 核

Panther Lake 在独立的低功耗岛上增加了低功耗 E 核（LP-E；Core Ultra X7 358H 为 4P + 8E + 4LP-E）。本节内容
都需要启动参数 `-hclpe`。没有该参数、芯片没有普通 E 核（4P + 4LP-E），或严格部分在启动时未能验证内核偏移时（该档位的
hook 会读取 `processor.pset`），LP-E 按 E 核处理：两层、不引导 pset、没有 `perflevel2`。`debug.hc_log` 会说明是哪种情况。

### 识别
类型为 Atom（CPUID 叶 `0x1A` 类型 `0x20`）且**没有 L3 缓存**（CPUID 叶 4 子叶 3 `EAX == 0`）的核心是 LP-E；
有 L3 条目的 Atom 是 E。这是 Linux（`hybrid_has_l3`）和 OpenBSD（`identcpu.c`）使用的规则。X7 358H 上全部
16 个 CPU 在线时，CPU 下标按 APIC id 排序：P 0–3（`0xf`）、E 4–11（`0xff0`）、LP-E 12–15（`0xf000`）。
离线 CPU 不会被探测，因此 `cpus=12` 得到 `LPE 0x0`，走两层 P/E 路径。

### 调度策略
有 LP-E 在线时，QoS 分桶变为：

| QoS | 普通模式 1–3 | 低功耗模式 4 |
|---|---|---|
| `MAINTENANCE`（1） | LP-E → E → P | LP-E → E → P |
| `BACKGROUND`（2）、模式 ≥3 的 `UTILITY`（3） | E → P → LP-E | LP-E → E → P |
| 前台（unspecified/legacy/user-initiated/user-interactive） | P → E → LP-E | P → E → LP-E |

模式 4 把后台严格限制在 E 类核（E + LP-E），并有 `hcboost` 防饥饿保护。只有所在 pset 中有 E 类核的 P 核才会拒绝后台
线程：每个 pset 有自己的运行队列，如果其中所有核心都拒绝，线程只能等待其他 pset 来窃取。因此也没有“仅 LP-E”模式。普通后台保持 E 优先，避免启动守护进程和普通后台工作落到较慢的 LP-E 上；LP-E 用于维护任务和显式
低功耗模式。这与 Linux EAS（`intel_pstate` 的 `hybrid_get_cost`）不同：Linux 有容量和能耗模型，会让轻载优先
LPE；OpenBSD 默认用 `sched_blockcpu` 屏蔽 LP-E。

`chHook` 按 pset 填充 `choose_processor_smt` 的两个掩码：class 1 在 `MAINTENANCE` 或模式 4 下得到
`pref = LP-E`、`mig = P | E`，普通后台/utility 得到 `pref = E`、`mig = LP-E`；前台得到 `pref = P`、
`mig = E | LP-E`（以及原有的 P 核 HT 竞争副线程和吞吐量变体）。事后检查会纠正内核“上次 CPU 空闲提示”快速路径，
强制精确的档位顺序。

### Processor set 与起始 pset
XNU 为每个 LLC 缓存对象创建一个 pset。Panther Lake 上 die 0 的 P+E 核共享一个 LLC 对象，die 1 的 LP-E 核得到
另一个，因此 P+E 和 LP-E 位于不同 pset。`choose_processor_smt` 会遍历所有 pset，可能返回与 `starting_pset`
不同的 processor，并持有**返回的** processor 所在 pset 的锁。因此空闲事后检查和 `bestEffCpu` 必须按
`fld(r, kProcPset)`（结果所在的 pset）过滤，而不是按起始 pset；`avHook` 使用当前 processor 的 pset。返回一个其
pset 锁未被持有的 processor 会破坏调度器（表现为 `thread_setrun` 中的 ticket lock panic）。

`choose_starting_pset` 默认从线程上次 CPU 所在的 pset 开始，这会让一度溢出到 LP-E 的前台线程在 P 核空闲时仍留在
LP-E。kext 在 LP-E 在线时挂钩 `_choose_starting_pset`（校验函数序言；`thread->affinity_set` 偏移从
`48 8b 86 <disp32> ... 48 85 c0` 字节中读取，25G342 上为 `0x570`）：class 2 从 P/P+E pset 开始；class 1 在
`MAINTENANCE` 和模式 4 下从 LP-E pset 开始，其余从 E pset 开始。实时线程、`affinity_set != NULL` 以及没有
LP-E 的系统不受影响。这只是起始偏好：第一个 pset 没有候选时，`choose_processor_smt` 仍会遍历 `next_pset`。

### perflevel2 与标签
内核只静态注册 `hw.perflevel0` 和 `hw.perflevel1`；即使 Apple Silicon 也没有 `perflevel2` 节点。LP-E 在线时，
kext 克隆 `perflevel1` 节点及其 11 个子节点，设置 `arg1 = 2`，清除 `CTLFLAG_PERMANENT`，并把
子节点注册到自己的列表。`hw` 节点不可扩展，因此在开启 `MachInfo::setKernelWriting` 时用一次写入把新节点链接到列表末尾
（此时中断关闭，不能调用会获取可睡眠锁的 `sysctl_register_oid`），并让 `hw.nperflevels` 返回
`3`：级别 0 = P "Performance"，级别 1 = E "Efficiency"，级别 2 = LP-E "Low Power"。总数
（`hw.physicalcpu(_max)` 和修正后的 `machdep.cpu` 总数）相加三个级别。没有 LP-E 时保持两级别布局。

活动监视器的 CPU 历史记录不使用 perflevel，而是读取 `IODeviceTree:/cpus` 的 `cluster-type` 第一个字节：
`'P'` → Performance，`'E'` → Efficiency，`'M'` → 第三类型；本 macOS 版本只对 Apple `hw.cpufamily`
`0xf76c5b1a` 接受 `'M'`（否则打印 `### Unsupported configuration!!`）。因此 LP-E 显示为 `'E'`。kext 不伪造
`hw.cpufamily`：Rosetta、dyld 和许多程序都会读取它，而且即使伪造，标签也只会是 "Optimized" 而不是 LP-E。

### 实测结果（Core Ultra X7 358H，macOS 26.7.3 / 25G342，#7 的原始版本）
4P + 8E + 4LP-E，16 个逻辑 CPU 全部在线，`P 0xf E 0xff0 LPE 0xf000`，`hw.nperflevels=3`，
`hw.perflevel0/1/2.physicalcpu = 4 / 8 / 4`，`hw.physicalcpu=16`。

| 检查项 | 结果 |
|---|---|
| `debug.hc_selftest` | `ok state 1`、`strict on`、`pset 0x28`、`boundproc 0x4b0` 等 |
| `debug.hc_log` | `CPUs: P 0xf E 0xff0 LPE 0xf000`；`starting_pset hooked, affinity off 0x570`；`scheduler: hooked, mode 2, strict available, pset steering`；`perflevel: 23 nodes + perflevel2`；`perflevel2: LP-E 4 log/4 phys L1d 32768 L2 4194304 x4` |
| 空闲 8 秒，接电源模式 2（计数器已清零） | `fg P/E/LPE = 12280/2234/311`（83% / 15% / 2%）；`bg LPE/E/P = 30/628/45`（约 89% 在 E）；`occ ... P 0.72/4 E 0.14/8 LPE 0.02/4`；`tools/cpuuse.c` 随负载变化 |
| 满载（`rustc`，约 14 核） | 16 个 CPU 全部 91–99%；`P 373%/400%`、`E 745%/800%`、`LPE 396%/400%`；前台溢出到 P/E，约 6% 在 LP-E |
| 详细启动日志 | E 优先的后台策略让启动守护进程留在 E；早期 LP-E 优先策略比 `cpus=12` 到 WindowServer 慢约 0.2–0.5 秒，已被取代 |

测试备注：编译 iGPU 驱动时曾发生整机硬死机，没有留下 panic 日志，与 CPU 调度无关（也用没有 LP-E 的静态
`cpus=12` 配置做过对比）；普通启动参数下 LP-E 在线，使用 `cpus=12` 时离线。

## 电源来源消息（所有 CPU）
自 0.5.2 起，所有 CPU 的电池/电源切换都改为事件驱动，取代上文所述的 5 秒轮询。`IOPMPowerSource` 的 general
interest（`kIOPMMessageBatteryStatusHasChanged`）和 `IOPMrootDomain` 的唤醒消息（`kIOMessageSystemHasPoweredOn` /
`kIOMessageSystemWillPowerOn`）触发检查，60 秒 `thread_call` 看门狗重新读取电源作为兜底；`hcpl1` 的 5 秒重新
应用定时器是独立的。`debug.hc_stat` 中的 `ev pwr` / `ev wake` 统计这两个订阅收到的回调次数（看门狗 tick 不
计入），并随其他计数器一起清零。

无论有没有 LP-E，电池/电源自动模式都默认关闭，需用 `hcpower=B,A` 或 `sysctl debug.hc_power="B,A"` 开启。

macOS 低电量模式（系统设置 → 电池）**尚未同步**。powerd 在用户态管理它并广播 Darwin 通知
`com.apple.system.lowpowermode` / `com.apple.powerd.lowpowermode.*`；开启时在 `IOPMrootDomain`、`sysctl` 或内核
二进制中没有找到内核可见属性或 IOKit 消息。同步它需要一个小用户态 helper 向 kext 写 sysctl/IOKit 属性，或轮询
私有偏好设置。

### 电源来源测试结果（Core Ultra X7 358H，macOS 26.7.3 / 25G342，#7 的原始版本）
| 检查项 | 结果 |
|---|---|
| 电池 → 电源 | 立即出现 `power battery -> mode 4`，随后 `power AC -> mode 2`；`ev pwr` 增加 |
| 唤醒 / root domain 消息 | `ev wake` 增加（开机第一分钟为 23） |
| 打开低电量模式 | `pmset -g` → `lowpowermode 1`，没有内核属性/消息；`debug.hc_mode` 仍为 2 |
