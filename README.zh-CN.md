# IntelHybridCores

**在 Intel macOS 上实现真实的 P 核与 E 核（Alder Lake / Raptor Lake / Panther Lake）** · [English](README.md) · [Português](README.pt-BR.md)

Intel 版 macOS 从未运行在混合架构 Mac 上，因此它把 Alder Lake 或 Raptor Lake 的每个核心都当成相同类型。内核
其实已经保留了 Apple Silicon 用来区分核心的大部分机制，只是从未使用；这个
[Lilu](https://github.com/acidanthera/Lilu) 插件把这些部分补齐。

## 提供什么

| 功能 | 效果 |
|---|---|
| QoS 调度 | 后台任务（Spotlight、Time Machine、照片分析）跑 E 核，前台跑 P 核 |
| `hw.nperflevels` / `hw.perflevel0/1` | `2` / "Performance" 与 "Efficiency"，包含真实核心数与缓存 |
| 活动监视器 → CPU 历史记录 | "Core 1 — Performance" … "Core 13 — Efficiency" |
| P 核超线程 | 前台任务避开繁忙 P 核的 HT 兄弟线程（类似 Linux ITMT） |
| `hw.physicalcpu` | 真实核心数（如 10 而不是 16）以及 "Hyper-Threading: Enabled" |
| 电池 ↔ 电源 | 根据电源自动切换模式（例如电池 4，接电源 2） |
| 包 PL1（可选） | 按电池/电源解除 BIOS 功耗限制（例如接电源 55 W → 157 W，与 Windows 一致） |
| 新版 macOS | 已知偏移表不匹配时，从指令签名解析内核偏移 |

## 测试结果（i5-13450HX，macOS 26.7.2）

按核心类型统计使用率，由 [`tools/cpuuse.c`](tools/cpuuse.c) 测量（100% = 一个核心完全满载），系统空闲并连接电源：

| 场景 | 无 IntelHybridCores（P/E） | 模式 2（P/E） | 模式 4（P/E） |
|---|---|---|---|
| 4 个后台循环 | 512% / 30% | 141% / 358% | 95% / 400% |
| 8 个后台循环 | 794% / 147% | 522% / 388% | 95% / 400% |
| 4 前台 + 8 后台 | 982% / 316% | 912% / 374% | 544% / 400% |
| 1 个前台循环 | 194% / 0% | 250% / 2% | 192% / 3% |

没有 IntelHybridCores 时，内核选择编号最小的空闲 CPU，它总是 P 核；E 核几乎不工作。

8 个后台循环持续 20 秒的封装功耗：

| | 接电源 | 电池 | 每焦耳工作量 |
|---|---|---|---|
| 模式 2 | 52 W | 30 W | 基准 |
| 模式 4 | 27 W | 18 W | 约低 30% |

模式 4 在重后台负载下把封装功耗减半（发热和风扇噪音更低，P 核空闲），但后台任务耗时更长，总能耗略高：
Intel E 核在睿频下不如 Apple Silicon 的 E 核高效。空闲时两种模式差不多（电池约 9.5 W）。

## 模式

`sysctl debug.hc_mode=N` 可运行时切换；启动参数 `hcmode=N` 设置启动模式（默认 **2**）。

| 模式 | 效果 |
|---|---|
| 0 | 关闭 |
| 1 | 后台和维护任务优先 E 核 |
| 2 | 在 1 基础上，其余任务优先 P 核；运行在 P 核上的后台任务在有空闲 E 核时迁走 |
| 3 | 在 2 基础上，`utility`（下载、导出）优先 E 核 |
| 4 | 在 3 基础上，后台任务**只能**跑 E 核（类似 Apple Silicon） |

实时线程（音频、视频）永远不会被干预。优先级被提升到 20 以上的后台线程（持有前台程序等待的锁）会逃逸
模式 4，避免前台卡死。

## 选项

| 启动参数 | 运行时 | 默认 | 作用 |
|---|---|---|---|
| `hcmode=N` | `debug.hc_mode` | 2 | 模式（见上表） |
| `hcpower=B,A` | `debug.hc_power` | 关 | 电池使用模式 B，接电源使用模式 A |
| `hcboost=N` | `debug.hc_boost` | 关 | 模式 4 保护：每 100 ms 内超过 N 次拒绝后放宽严格模式 |
| `hcpl1=B,A` | `debug.hc_pl1` | 关 | 电池/接电源时的封装 PL1 瓦数（`0` = BIOS，`msr` = 复制 MSR 0x610） |
| `-hclpe` | | 关闭 | 把 LP-E 核（Panther Lake）作为独立的第三档 |
| `-hctput` | `debug.hc_tput` | 关 | 吞吐优先：E 核排在 P 核 HT 兄弟线程之前 |
| `-hcsmtoff` | `debug.hc_smt` | 开 | 超线程感知 |
| `hcperf=N` | `debug.hc_perf` | 2 | 修正哪些核心总数 |
| `-hcresolve` / `-hcnoresolve` | | 自动 | 强制从指令签名解析偏移 / 只用偏移表 |
| `-hcoff`、`-hcschedoff`、`-hcperfoff` | | | 全部关闭 / 不挂钩调度器 / 关闭 `hw.perflevel` 与标签 |

每个选项的详细说明见 [docs/DETAILS.zh-CN.md](docs/DETAILS.zh-CN.md)。

## 安装

1. Lilu 1.6.4 或更新版本、混合架构 Intel CPU，并且 **CpuTopologyRebuild 已禁用或使用 `ctrsmt=off`**（它的其他
   模式会把 E 核变成 SMT 兄弟线程，调度部分会自行关闭，`state 6`）。
2. 将 `IntelHybridCores.kext` 复制到 `EFI/OC/Kexts`，并在 `Kernel → Add` 中排在 Lilu 之后添加。
3. 重启并检查：

```bash
sysctl debug.hc_selftest debug.hc_stat hw.nperflevels hw.physicalcpu
```

`hc_selftest` 应以 `ok` 开头；`hc_stat` 应显示 `state 1`（调度器已挂钩）和 `strict-ok`（模式 4 可用）。
`sysctl debug.hc_log` 会显示安装了哪些部分以及跳过原因。

## 兼容性

仅支持 macOS 26（Tahoe）。已测试的 CPU 及各自运行的版本：

| CPU | 核心 | 机器 | macOS | 版本 | 报告 |
|---|---|---|---|---|---|
| i5-13450HX | 6P + 4E | Dell G15 5530 | 26.7.2, 26.7.3 | 0.5.2 | 开发者的机器 |
| i9-13900H | 6P + 8E | 笔记本 | 26.7.3 | 0.2.0 | [#1](https://github.com/rodgod-rr/IntelHybridCores/issues/1) |
| i7-12700F | 8P + 4E | 台式机 | 26.7.3 | 0.2.0 | [#2](https://github.com/rodgod-rr/IntelHybridCores/issues/2) |
| i5-13400TEF | 6P + 4E | 台式机 | 26.7.3 | 0.5.0 | [#5](https://github.com/rodgod-rr/IntelHybridCores/issues/5)；早期启动 panic，0.5.1 已修复 |
| i5-1335U | 2P + 8E | ThinkPad L13 Yoga Gen 4 | 26.7.3 | 0.5.1 | [#6](https://github.com/rodgod-rr/IntelHybridCores/issues/6) |
| i5-12450H | 4P + 4E | Acer Aspire 5 A515-57 | 26.7.3 | 0.5.1 | [XeGfx #14](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/14) |
| i5-1235U | 2P + 8E | ASUS Vivobook 15 X1504ZA | 26.7.4 | 0.5.1 | [XeGfx #10](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/10) |
| i7-1265U | 2P + 8E | Dell Latitude 7430 | 26.7.3 | 0.5.1 | [XeGfx #9](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/9)；使用中，未提供自检输出 |
| Core Ultra X7 358H | 4P + 8E + 4LP-E | Honor MagicBook Pro 16 | 26.7.3 | #7 原始版本 | [#7](https://github.com/rodgod-rr/IntelHybridCores/pull/7)；LP-E 档位 |

i5-12500H（4P + 8E）也通过非官方移植在 macOS 15.8.4 上运行（[XeGfx #13](https://github.com/rodgod-rr/XeGfx-intel-drivers/issues/13)）；本构建无法在该系统上加载。
欢迎提供其他 CPU 的报告：请附上 `debug.hc_selftest` 和 `debug.hc_stat`。

内核偏移来自 26.7.2 (25G332) 和 26.7.3 (25G342)。在其他 macOS 26 版本上偏移从指令签名解析；无法唯一确定的部分保持关闭。请准备救援 U 盘。

## Panther Lake / LP-E 核

Panther Lake 增加了第三类核心：低功耗 E 核（LP-E）。kext 通过 CPUID 识别它们（Atom 类型且无 L3 缓存：CPUID.1A
类型 `0x20` 且 CPUID.4.3 `EAX == 0`，与 Linux、OpenBSD 的规则相同），设置启动参数
**`-hclpe`** 时把它们放入独立的 `LPE` 档位。该档位只在一台机器上测试过，因此默认关闭。没有 `-hclpe`、芯片没有普通
E 核（4P + 4LP-E），或启动时无法验证所需的内核偏移时，LP-E 按 E 核处理，保持两层行为。

设置 `-hclpe` 且有 LP-E 在线时：

- `MAINTENANCE`（QoS 1）优先 **LP-E → E → P**；普通 `BACKGROUND`/`UTILITY` 优先 **E → P → LP-E**（启动和普通
  后台保持在 E 核）；前台优先 **P → E → LP-E**。模式 4 优先 LP-E，并把后台严格限制在
  E 类核（E + LP-E）。
- `hw.nperflevels` 为 `3`：`hw.perflevel0` Performance（P）、`hw.perflevel1` Efficiency（E）、`hw.perflevel2`
  Low Power（LP-E）。内核只静态注册两个 perflevel 节点；有 LP-E 时由 kext 添加 `perflevel2`。活动监视器把 LP-E
  标记为 Efficiency（`E`）；它的 `M`/Optimized 第三类型只对 Apple `hw.cpufamily` `0xf76c5b1a` 有效。
- P+E 和 LP-E 可能位于不同的 processor set；`choose_processor_smt` 的选择按返回 processor 的 pset 过滤，
  `choose_starting_pset` 按类别引导起始 pset（实时线程和显式 affinity set 不受影响）。
- `debug.hc_stat` 会显示 `LPE`、拆分后的 `bg`/`fg`/`utility` 计数以及 LP-E 占用；`tools/cpuuse.c` 输出
  `P / E / LPE`。

### Panther Lake 实测结果（Core Ultra X7 358H，macOS 26.7.3）

由 [@laeo](https://github.com/laeo) 使用 #7 的原始版本测得，早于 0.5.2 的修改。

4P + 8E + 4LP-E，16 个逻辑 CPU 全部在线（`P 0xf E 0xff0 LPE 0xf000`），`hw.nperflevels=3`，
`hw.perflevel0/1/2.physicalcpu = 4 / 8 / 4`：

| 检查项 | 结果 |
|---|---|
| `hc_selftest` / `hc_stat` | `ok state 1 strict-ok`、`pset steering`、`perflevel2` 已注册（23 个节点 + perflevel2） |
| 空闲 8 秒采样，模式 2（接电源） | 前台选择 `P/E/LPE = 12280/2234/311`（83% / 15% / 2%）；后台 `LPE/E/P = 30/628/45`（约 89% 在 E）；占用 `P 0.72/4`、`E 0.14/8`、`LPE 0.02/4` |
| 满载（`rustc`，约 14 核） | 16 个 CPU 全部 91–99% 繁忙（`P 373%/400%`、`E 745%/800%`、`LPE 396%/400%`）；前台溢出到 P/E，约 6% 在 LP-E |

`-v` 详细启动时，E 优先的后台策略让启动守护进程不落到 LP-E；早期 LP-E 优先策略会让启动日志明显慢于
`cpus=12`（到 WindowServer 慢约 0.2–0.5 秒），已被上面策略取代。

## 电源来源消息（所有 CPU）

自 0.5.2 起，所有 CPU 的电池/电源切换都改为事件驱动，取代旧的 5 秒电池轮询。kext 在 `IOPMPowerSource` 注册
general interest（`kIOPMMessageBatteryStatusHasChanged`），在 `IOPMrootDomain` 注册唤醒消息
（`kIOMessageSystemHasPoweredOn` / `kIOMessageSystemWillPowerOn`），并以 60 秒 `thread_call` 看门狗兜底。
自动模式默认关闭，需用 `hcpower=B,A` 或 `sysctl debug.hc_power="B,A"` 开启。`debug.hc_stat`
增加 `ev pwr` / `ev wake` 回调计数。macOS 的低电量模式（系统设置 → 电池）尚未同步：它只暴露在用户态
（`powerd` / `com.apple.system.lowpowermode`），没有内核可见属性或 IOKit 消息。

### 电源来源测试结果（Core Ultra X7 358H，macOS 26.7.3）

| 检查项 | 结果 |
|---|---|
| 电池/电源事件 | 拔电 → `power battery -> mode 4`，插电 → `power AC -> mode 2`；`ev pwr` 立即增加 |
| 唤醒 | `IOPMrootDomain` 消息使 `ev wake` 增加（开机第一分钟为 23） |
| 低电量模式 | 打开后（`pmset -g` → `lowpowermode 1`）没有出现内核属性或事件，`hc_mode` 仍是 2 |

## 构建

```bash
DEPS=/folder/with/MacKernelSDK+Lilu.kext bash build.sh
```

二进制文件在 [`dist/`](dist)，更新记录见 [CHANGELOG.md](CHANGELOG.md)，内部原理见
[docs/DETAILS.zh-CN.md](docs/DETAILS.zh-CN.md)。

## 贡献者

感谢所有参与测试、报告问题和修复的人：

- [@adjirade](https://github.com/adjirade)：基于指令签名的内核偏移解析以及模式 4 防饥饿保护（fork）。
- [@lamjiidii1](https://github.com/lamjiidii1)：无 `hw.perflevel1` 时的 P/E 标签以及 `tools/check-layout.py`（fork）。
- [@vikenzo196](https://github.com/vikenzo196)：i9-13900H（6P + 8E）功耗数据报告及 `ctrsmt=full` 说明（#1）。
- [@Unreal-3D](https://github.com/Unreal-3D)：i7-12700F（8P + 4E）报告（#2）。
- [@JasonBournehu](https://github.com/JasonBournehu)：发现并分析 0.5.1 修复的早期启动路由竞争问题（#5）。
- [@laeo](https://github.com/laeo)：Panther Lake 的 LP-E 档位、事件驱动的电池/电源切换以及中文文档（#7）。

## 许可与致谢

MIT，© 2026 Rodrigo Lacerda Rangel Santos。使用 [Lilu](https://github.com/acidanthera/Lilu) 和
[MacKernelSDK](https://github.com/acidanthera/MacKernelSDK)。基于指令签名解析偏移和模式 4 保护来自
[adjirade 的 fork](https://github.com/adjirade/IntelHybridCores)；无 `hw.perflevel1` 的 P/E 标签与
`check-layout.py` 来自 [lamjiidii1 的 fork](https://github.com/lamjiidii1/IntelHybridCores)。与 Apple 或 Intel 无关。
